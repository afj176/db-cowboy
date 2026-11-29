// Members of struct Workspace (main.cpp). Included inside the struct body; not compiled on its own.
    void query(bool plan, bool all = false) {
        if (busy || uri.empty()) return;
        auto page = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        if (page < 0) return;
        auto editor = queryTabs[page].editor;
        auto source = editorContents(editor);
        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
        GtkTextIter start, end;
        SQLLanguage::StatementRange selection{0, source.size()};
        if (!all) {
            selection = SQLLanguage::currentRange(source, editorCaret(editor, source)).value_or(SQLLanguage::StatementRange{0, 0});
        }
        if (!all && gtk_text_buffer_get_selection_bounds(buffer, &start, &end)) {
            std::unique_ptr<char, decltype(&g_free)> picked(gtk_text_buffer_get_text(buffer, &start, &end, false), g_free);
            if (!SQLLanguage::trim(picked.get()).empty()) {
                const auto offset = static_cast<size_t>(g_utf8_offset_to_pointer(source.c_str(),
                    gtk_text_iter_get_offset(&start)) - source.c_str());
                selection = {offset, offset + std::char_traits<char>::length(picked.get())};
            }
        }
        auto sql = source.substr(selection.start, selection.end - selection.start);
        auto ranges = SQLLanguage::statementRanges(sql);
        std::vector<std::string> statements;
        for (auto& range : ranges) {
            range.start += selection.start;
            range.end += selection.start;
            statements.push_back(source.substr(range.start, range.end - range.start));
        }
        if (statements.empty()) {
            gtk_label_set_text(GTK_LABEL(status), "Place the caret in a statement or select SQL to run.");
            return;
        }
        if (plan && statements.size() > 1) {
            gtk_label_set_text(GTK_LABEL(status), "Select one statement to explain.");
            return;
        }
        const std::string_view prefix = plan ? "EXPLAIN (VERBOSE, FORMAT JSON)\n" : "";
        auto diagnose = sqlDiagnostic(editor, std::move(source), std::move(ranges), prefix.size());
        if (!plan && !gtk_check_button_get_active(GTK_CHECK_BUTTON(readOnlySQL))) {
            reviewSQL(page, std::move(sql), std::move(statements), std::move(diagnose));
            return;
        }
        const bool batchMode = !plan && (all || statements.size() > 1);
        if (plan) statements.front().insert(0, prefix);
        auto batch = std::make_shared<std::vector<Result>>();
        auto cancellation = std::make_shared<SQLCancellation>();
        const auto started = g_get_monotonic_time();
        perform(uri, [batch, batchMode, cancellation, statements = std::move(statements)](const auto& address, const auto& credential) {
                *batch = Database(address, credential).readBatch(statements, cancellation.get(), !batchMode);
                return Result{};
            }, [this, page, batch, plan, sql, batchMode, started](Result) {
                recordQuery(sql, plan, *batch, (g_get_monotonic_time() - started) / G_TIME_SPAN_MILLISECOND);
                auto& tab = queryTabs[page];
                if (plan) {
                    const auto& rows = batch->front().rows;
                    tab.plans.push_back(std::make_shared<PostgresPlan>(rows.empty() || rows.front().empty() ? "" : rows.front().front()));
                    tab.selectedPlan = tab.plans.size() - 1;
                } else {
                    tab.plans.clear();
                    tab.selectedPlan.reset();
                    if (batchMode) {
                        tab.batch = std::move(*batch);
                        tab.selectedResult = tab.batch.size() - 1;
                    } else {
                        tab.batch.clear();
                        tab.selectedResult = 0;
                        tab.result = std::move(batch->front());
                        tab.heading = "Query results";
                    }
                }
                showTab(page);
            }, password, plan ? "Reading planner estimates…" : batchMode ? "Running read-only statement batch…" : "Running read-only SQL…",
            cancellation, std::move(diagnose));
    }

    void reviewSQL(int page, std::string sql, std::vector<std::string> statements, SQLDiagnostic diagnose) {
        auto modal = queryWindow("Execute with writes enabled?", 600, 380);
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(body, 12);
        gtk_box_append(GTK_BOX(body), label(gtk_label_get_text(GTK_LABEL(endpoint))));
        if (activeProduction) gtk_box_append(GTK_BOX(body), label("Production connection"));
        gtk_box_append(GTK_BOX(body), label("DB Cowboy will commit these statements in one transaction if all succeed."));
        auto preview = gtk_text_view_new();
        gtk_text_view_set_editable(GTK_TEXT_VIEW(preview), false);
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(preview), true);
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(preview)), sql.c_str(), -1);
        gtk_box_append(GTK_BOX(body), scroller(preview));
        auto actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_halign(actions, GTK_ALIGN_END);
        auto cancel = gtk_button_new_with_label("Cancel");
        auto apply = gtk_button_new_with_label("Execute & commit");
        gtk_widget_add_css_class(apply, "destructive-action");
        gtk_box_append(GTK_BOX(actions), cancel);
        gtk_box_append(GTK_BOX(actions), apply);
        gtk_box_append(GTK_BOX(body), actions);
        gtk_window_set_child(GTK_WINDOW(modal), body);
        gtk_window_set_focus(GTK_WINDOW(modal), cancel);
        g_signal_connect_swapped(cancel, "clicked", G_CALLBACK(gtk_window_destroy), modal);
        struct Review {
            Workspace* owner;
            GtkWidget* modal;
            int page;
            std::string sql;
            std::vector<std::string> statements;
            SQLDiagnostic diagnose;
        };
        auto review = new Review{this, modal, page, std::move(sql), std::move(statements), std::move(diagnose)};
        g_object_set_data_full(G_OBJECT(apply), "write-review", review, +[](gpointer data) { delete static_cast<Review*>(data); });
        g_signal_connect(apply, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto& review = *static_cast<Review*>(data);
            review.owner->runReviewedSQL(review.page, std::move(review.sql), std::move(review.statements), std::move(review.diagnose));
            gtk_window_destroy(GTK_WINDOW(review.modal));
        }), review);
        gtk_window_present(GTK_WINDOW(modal));
    }

    void runReviewedSQL(int page, std::string sql, std::vector<std::string> statements, SQLDiagnostic diagnose) {
        if (busy || uri.empty() || gtk_check_button_get_active(GTK_CHECK_BUTTON(readOnlySQL))) return;
        auto batch = std::make_shared<std::vector<Result>>();
        auto cancellation = std::make_shared<SQLCancellation>();
        const auto started = g_get_monotonic_time();
        perform(uri, [batch, cancellation, statements = std::move(statements)](const auto& address, const auto& credential) {
            *batch = Database::writeBatch(address, credential, statements, cancellation.get());
            return Result{};
        }, [this, page, batch, sql = std::move(sql), started](Result) {
            recordQuery(sql, false, *batch, (g_get_monotonic_time() - started) / G_TIME_SPAN_MILLISECOND);
            queryTabs[page].batch = std::move(*batch);
            queryTabs[page].plans.clear();
            queryTabs[page].selectedPlan.reset();
            queryTabs[page].selectedResult = queryTabs[page].batch.size() - 1;
            showTab(page);
            auto count = queryTabs[page].batch.size();
            refreshSchema("Committed " + std::to_string(count) + (count == 1 ? " statement." : " statements."));
        }, password, "Executing confirmed SQL…", cancellation, std::move(diagnose));
    }

    SQLDiagnostic sqlDiagnostic(GtkWidget* editor, std::string document,
                                std::vector<SQLLanguage::StatementRange> ranges, size_t prefixLength = 0) {
        return [this, editor, document = std::move(document), ranges = std::move(ranges), prefixLength](const PostgresStatementError& error) {
            const auto position = error.position - static_cast<int>(prefixLength);
            if (position < 1 || !error.statement || *error.statement >= ranges.size() || activeEditor() != editor ||
                editorContents(editor) != document) return;
            const auto range = ranges[*error.statement];
            const auto characters = g_utf8_strlen(document.data() + range.start, range.end - range.start);
            if (position - 1 > characters) return;
            const auto offset = g_utf8_strlen(document.data(), range.start) + position - 1;
            auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
            GtkTextIter start, end;
            gtk_text_buffer_get_iter_at_offset(buffer, &start, offset);
            end = start;
            if (position - 1 < characters) gtk_text_iter_forward_char(&end);
            gtk_text_buffer_select_range(buffer, &start, &end);
            gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(editor), gtk_text_buffer_get_insert(buffer));
            gtk_widget_grab_focus(editor);
        };
    }

    static size_t editorCaret(GtkWidget* editor, const std::string& text) {
        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
        GtkTextIter position;
        gtk_text_buffer_get_iter_at_mark(buffer, &position, gtk_text_buffer_get_insert(buffer));
        return static_cast<size_t>(g_utf8_offset_to_pointer(text.c_str(), gtk_text_iter_get_offset(&position)) - text.c_str());
    }

    GtkWidget* activeEditor() const {
        auto page = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        return page >= 0 && static_cast<size_t>(page) < queryTabs.size() ? queryTabs[page].editor : nullptr;
    }

    void formatSQL() {
        auto editor = activeEditor();
        if (busy || !editor) return;
        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
        GtkTextIter start, end;
        const auto selected = gtk_text_buffer_get_selection_bounds(buffer, &start, &end);
        if (!selected) gtk_text_buffer_get_bounds(buffer, &start, &end);
        std::unique_ptr<char, decltype(&g_free)> sql(gtk_text_buffer_get_text(buffer, &start, &end, false), g_free);
        auto formatted = SQLLanguage::format(sql.get());
        if (formatted == sql.get()) return;
        const auto offset = gtk_text_iter_get_offset(&start);
        gtk_text_buffer_begin_user_action(buffer);
        gtk_text_buffer_delete(buffer, &start, &end);
        gtk_text_buffer_insert(buffer, &start, formatted.c_str(), -1);
        if (selected) {
            gtk_text_buffer_get_iter_at_offset(buffer, &end, offset);
            gtk_text_buffer_select_range(buffer, &start, &end);
        } else gtk_text_buffer_place_cursor(buffer, &start);
        gtk_text_buffer_end_user_action(buffer);
    }

    void completeSQL() {
        auto editor = activeEditor();
        if (busy || !editor) return;
        auto source = editorContents(editor);
        auto caret = editorCaret(editor, source);
        auto context = SQLLanguage::completionContext(source, caret);
        if (!context) {
            gtk_label_set_text(GTK_LABEL(status), "Place the caret outside a quoted value or comment.");
            return;
        }
        auto prefix = source.substr(context->start, caret - context->start);
        if (uri.empty()) {
            showCompletions(editor, source, context->start, caret,
                context->qualifier.empty() ? SQLLanguage::complete(prefix, {}) : std::vector<SQLLanguage::Suggestion>{});
            return;
        }
        execute(uri, [prefix, qualifier = context->qualifier](Database& db) { return db.completions(prefix, qualifier); },
            [this, editor, source, start = context->start, caret, prefix, qualified = !context->qualifier.empty()](Result result) {
                std::vector<SQLLanguage::Suggestion> catalog;
                for (const auto& row : result.rows)
                    catalog.push_back({row[0], row[1], row[2]});
                showCompletions(editor, source, start, caret, qualified ? catalog : SQLLanguage::complete(prefix, catalog));
            });
    }

    void showCompletions(GtkWidget* editor, const std::string& source, size_t start, size_t end,
                         const std::vector<SQLLanguage::Suggestion>& suggestions) {
        auto dialog = gtk_window_new();
        gtk_window_set_title(GTK_WINDOW(dialog), "SQL completions");
        gtk_window_set_transient_for(GTK_WINDOW(dialog), GTK_WINDOW(window));
        gtk_window_set_destroy_with_parent(GTK_WINDOW(dialog), true);
        gtk_window_set_modal(GTK_WINDOW(dialog), true);
        gtk_window_set_default_size(GTK_WINDOW(dialog), 510, 350);
        auto list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        pad(list, 12);
        gtk_window_set_child(GTK_WINDOW(dialog), scroller(list));
        if (suggestions.empty()) gtk_box_append(GTK_BOX(list), label("No matches."));
        for (const auto& suggestion : suggestions) {
            auto button = gtk_button_new_with_label((suggestion.label + "  ·  " + suggestion.kind).c_str());
            gtk_box_append(GTK_BOX(list), button);
            struct Insert {
                GtkWidget* dialog;
                GtkWidget* editor;
                std::string source, insertion;
                size_t start, end;
            };
            auto item = new Insert{dialog, editor, source, suggestion.insertion, start, end};
            g_signal_connect_data(button, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
                auto action = static_cast<Insert*>(data);
                if (editorContents(action->editor) == action->source) {
                    auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(action->editor));
                    GtkTextIter from;
                    GtkTextIter to;
                    gtk_text_buffer_get_iter_at_offset(buffer, &from, g_utf8_strlen(action->source.c_str(), action->start));
                    gtk_text_buffer_get_iter_at_offset(buffer, &to, g_utf8_strlen(action->source.c_str(), action->end));
                    gtk_text_buffer_begin_user_action(buffer);
                    gtk_text_buffer_delete(buffer, &from, &to);
                    gtk_text_buffer_insert(buffer, &from, action->insertion.c_str(), -1);
                    gtk_text_buffer_place_cursor(buffer, &from);
                    gtk_text_buffer_end_user_action(buffer);
                }
                gtk_window_destroy(GTK_WINDOW(action->dialog));
            }), item, +[](gpointer data, GClosure*) { delete static_cast<Insert*>(data); }, G_CONNECT_DEFAULT);
        }
        gtk_window_present(GTK_WINDOW(dialog));
    }
