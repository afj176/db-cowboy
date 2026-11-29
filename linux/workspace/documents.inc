// Members of struct Workspace (main.cpp). Included inside the struct body; not compiled on its own.
    static std::string documentName(GFile* file) {
        std::unique_ptr<char, decltype(&g_free)> name(g_file_get_basename(file), g_free);
        if (!name) return "query.sql";
        if (g_utf8_validate(name.get(), -1, nullptr)) return name.get();
        std::unique_ptr<char, decltype(&g_free)> display(g_filename_display_name(name.get()), g_free);
        return display.get();
    }

    void documentError(GError* error) {
        if (closing || !error || g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED) ||
            g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) return;
        gtk_label_set_text(GTK_LABEL(status), error->message);
    }

    void openSQLDraft(const std::string& name, std::string sql) {
        auto suffix = name.rfind('.');
        auto tabName = suffix == 0 ? name : name.substr(0, suffix);
        switchHome(false);
        addTab(SQLDraft{std::move(tabName), std::move(sql)});
        gtk_widget_grab_focus(queryTabs.back().editor);
        gtk_label_set_text(GTK_LABEL(status), ("Opened " + name + " as a SQL draft.").c_str());
    }

    void openSQLFile() {
        if (busy) return;
        auto dialog = gtk_file_dialog_new();
        gtk_file_dialog_set_title(dialog, "Open SQL file");
        limitSQLFileDialog(dialog);
        busy = true;
        updateControls();
        g_application_hold(G_APPLICATION(app));
        gtk_file_dialog_open(dialog, GTK_WINDOW(window), nullptr, +[](GObject* source, GAsyncResult* result, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            GError* error = nullptr;
            auto file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, &error);
            if (!file) {
                self->documentError(error);
                g_clear_error(&error);
                self->busy = false;
                if (!self->closing) self->updateControls();
                g_application_release(G_APPLICATION(self->app));
                return;
            }
            if (!self->closing) gtk_label_set_text(GTK_LABEL(self->status), "Opening SQL file…");
            g_file_load_bytes_async(file, nullptr, +[](GObject* source, GAsyncResult* result, gpointer data) {
                auto self = static_cast<Workspace*>(data);
                GError* error = nullptr;
                auto file = G_FILE(source);
                std::unique_ptr<GBytes, decltype(&g_bytes_unref)> bytes(g_file_load_bytes_finish(file, result, nullptr, &error), g_bytes_unref);
                self->busy = false;
                if (!self->closing) {
                    if (bytes) {
                        try {
                            gsize size{};
                            auto text = static_cast<const char*>(g_bytes_get_data(bytes.get(), &size));
                            self->openSQLDraft(documentName(file), decodeSQLFile({text ? text : "", size}));
                        } catch (const std::exception& failure) { gtk_label_set_text(GTK_LABEL(self->status), failure.what()); }
                    } else self->documentError(error);
                    self->updateControls();
                }
                g_clear_error(&error);
                g_application_release(G_APPLICATION(self->app));
            }, self);
            g_object_unref(file);
        }, this);
        g_object_unref(dialog);
    }

    void saveDocument(std::string contents, const std::string& name, const char* title, std::string completion) {
        struct Document { Workspace* owner; std::string contents, completion; };
        auto payload = new Document{this, std::move(contents), std::move(completion)};
        auto dialog = gtk_file_dialog_new();
        gtk_file_dialog_set_title(dialog, title);
        gtk_file_dialog_set_initial_name(dialog, name.c_str());
        g_application_hold(G_APPLICATION(app));
        gtk_file_dialog_save(dialog, GTK_WINDOW(window), nullptr, +[](GObject* source, GAsyncResult* result, gpointer data) {
            std::unique_ptr<Document> document(static_cast<Document*>(data));
            auto owner = document->owner;
            GError* error = nullptr;
            auto file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, &error);
            if (!file) {
                owner->documentError(error);
                g_clear_error(&error);
                g_application_release(G_APPLICATION(owner->app));
                return;
            }
            auto bytes = g_bytes_new(document->contents.data(), document->contents.size());
            g_file_replace_contents_bytes_async(file, bytes, nullptr, false, G_FILE_CREATE_NONE, nullptr,
                +[](GObject* source, GAsyncResult* result, gpointer data) {
                    std::unique_ptr<Document> document(static_cast<Document*>(data));
                    auto owner = document->owner;
                    auto file = G_FILE(source);
                    GError* error = nullptr;
                    auto saved = g_file_replace_contents_finish(file, result, nullptr, &error);
                    if (saved && !owner->closing && !owner->busy)
                        gtk_label_set_text(GTK_LABEL(owner->status), (document->completion + " " + documentName(file)).c_str());
                    else if (!owner->busy) owner->documentError(error);
                    g_clear_error(&error);
                    g_application_release(G_APPLICATION(owner->app));
                }, document.release());
            g_bytes_unref(bytes);
            g_object_unref(file);
        }, payload);
        g_object_unref(dialog);
    }

    void saveSQLFile() {
        const auto page = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        if (busy || page < 0 || static_cast<size_t>(page) >= queryTabs.size()) return;
        const auto& tab = queryTabs[page];
        auto name = tab.title;
        std::ranges::replace(name, '/', '_');
        if (!ResultGridOptions::fold(name).ends_with(".sql")) name += ".sql";
        saveDocument(editorContents(tab.editor), name, "Save SQL file", "Saved");
    }

    void exportRows(bool asJSON) {
        if (busy || displayed.columns.empty()) return;
        auto visible = ResultGridOptions::select(displayed, visibleResultRows);
        saveDocument(asJSON ? visible.json() : visible.csv(), asJSON ? "results.json" : "results.csv",
                     "Export displayed rows", "Exported " + std::to_string(visible.rows.size()) + " displayed rows to");
    }

    void copyResultSelection() {
        if (busy) return;
        std::vector<size_t> rows;
        for (const auto row : visibleResultRows) {
            if (checkedRows.empty() ? row == selectedRow : checkedRows.contains(row)) rows.push_back(row);
        }
        if (rows.empty()) return;
        gdk_clipboard_set_text(gtk_widget_get_clipboard(window), displayed.clipboardTable(rows).c_str());
        const auto notice = "Copied " + std::to_string(rows.size()) + (rows.size() == 1 ? " row." : " rows.");
        gtk_label_set_text(GTK_LABEL(status), notice.c_str());
    }

    void copySelectedRow() {
        if (busy || selectedRow >= displayed.rows.size()) return;
        gdk_clipboard_set_text(gtk_widget_get_clipboard(window), displayed.json(selectedRow).c_str());
        gtk_label_set_text(GTK_LABEL(status), "Row copied as JSON.");
    }

    std::function<void(ResultChart::Definition)> chartSave(GtkWidget* editor) {
        if (!editor) return {};
        return [this, editor](ResultChart::Definition definition) {
            auto tab = std::ranges::find(queryTabs, editor, &QueryTab::editor);
            if (tab == queryTabs.end()) return;
            auto chart = std::ranges::find(tab->charts, definition.id, &ResultChart::Definition::id);
            if (chart == tab->charts.end()) tab->charts.push_back(std::move(definition));
            else *chart = std::move(definition);
            flushDrafts();
            updateControls();
        };
    }

    void openNewChart() {
        if (busy || visibleResultRows.empty()) return;
        auto index = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        auto editor = index >= 0 && queryTabs[index].editor == displayedQueryEditor ? displayedQueryEditor : nullptr;
        size_t slot = editor && !queryTabs[index].batch.empty() ? queryTabs[index].selectedResult : 0;
        ResultChart::open(GTK_WINDOW(window), ResultGridOptions::select(displayed, visibleResultRows),
                          {}, slot, chartSave(editor));
    }

    std::optional<Result> chartResult(const QueryTab& tab, size_t slot) const {
        const auto selected = tab.batch.empty() ? 0 : tab.selectedResult;
        if (displayedQueryEditor == tab.editor && slot == selected && !displayed.columns.empty())
            return ResultGridOptions::select(displayed, visibleResultRows);
        if (!tab.batch.empty() && slot < tab.batch.size() && !tab.batch[slot].columns.empty()) return tab.batch[slot];
        if (tab.batch.empty() && slot == 0 && !tab.result.columns.empty()) return tab.result;
        return {};
    }

    void showSavedCharts() {
        auto index = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        if (busy || index < 0 || queryTabs[index].charts.empty()) return;
        const auto& tab = queryTabs[index];
        auto modal = queryWindow("Saved charts", 580, 360);
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(body, 14);
        gtk_window_set_child(GTK_WINDOW(modal), body);
        auto heading = label(tab.title);
        gtk_widget_add_css_class(heading, "title-3");
        gtk_box_append(GTK_BOX(body), heading);
        auto rows = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        for (const auto& chart : tab.charts) {
            auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
            auto fields = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
            auto name = label(chart.title.empty() ? "Chart" : chart.title);
            gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
            auto detail = "Result " + std::to_string(chart.resultSet + 1);
            const auto available = chartResult(tab, chart.resultSet).has_value();
            gtk_box_append(GTK_BOX(fields), name);
            gtk_box_append(GTK_BOX(fields), label(available ? detail : "Run query to load " + detail));
            gtk_widget_set_hexpand(fields, true);
            gtk_box_append(GTK_BOX(row), fields);
            auto open = gtk_button_new_with_label("Open");
            gtk_widget_set_sensitive(open, available);
            auto remove = gtk_button_new_with_label("Remove");
            struct Action {
                Workspace* workspace;
                GtkWindow* modal;
                GtkWidget* editor;
                ResultChart::Definition chart;
            };
            auto action = new Action{this, GTK_WINDOW(modal), tab.editor, chart};
            g_object_set_data_full(G_OBJECT(row), "saved-chart", action, +[](gpointer data) {
                delete static_cast<Action*>(data);
            });
            g_signal_connect_swapped(open, "clicked", G_CALLBACK(+[](Action* selected) {
                const auto action = *selected;
                auto& self = *action.workspace;
                auto tab = std::ranges::find(self.queryTabs, action.editor, &QueryTab::editor);
                if (tab == self.queryTabs.end()) return;
                auto result = self.chartResult(*tab, action.chart.resultSet);
                if (!result) return;
                gtk_window_destroy(action.modal);
                ResultChart::open(GTK_WINDOW(self.window), std::move(*result), action.chart,
                                  action.chart.resultSet, self.chartSave(action.editor));
            }), action);
            g_signal_connect_swapped(remove, "clicked", G_CALLBACK(+[](Action* selected) {
                const auto action = *selected;
                auto& self = *action.workspace;
                auto tab = std::ranges::find(self.queryTabs, action.editor, &QueryTab::editor);
                if (tab == self.queryTabs.end()) return;
                std::erase_if(tab->charts, [&](const auto& current) { return current.id == action.chart.id; });
                gtk_window_destroy(action.modal);
                self.flushDrafts();
                self.updateControls();
                self.showSavedCharts();
            }), action);
            gtk_box_append(GTK_BOX(row), open);
            gtk_box_append(GTK_BOX(row), remove);
            gtk_box_append(GTK_BOX(rows), row);
        }
        gtk_box_append(GTK_BOX(body), scroller(rows));
        auto done = gtk_button_new_with_label("Done");
        gtk_widget_set_halign(done, GTK_ALIGN_END);
        g_signal_connect_swapped(done, "clicked", G_CALLBACK(gtk_window_destroy), modal);
        gtk_box_append(GTK_BOX(body), done);
        gtk_window_present(GTK_WINDOW(modal));
    }
