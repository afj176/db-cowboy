// Members of struct Workspace (main.cpp). Included inside the struct body; not compiled on its own.
    void openRelationships(bool wholeSchema = false) {
        if (busy || selection < 0 || uri.empty()) return;
        const auto focus = relations.at(static_cast<size_t>(selection));
        execute(uri, [focus, wholeSchema](Database& db) { return db.relationshipGraph(focus, wholeSchema); },
            [this, focus, wholeSchema](Result result) {
                showRelationships(focus, wholeSchema, Database::decodeRelationshipGraph(result));
            });
    }

    void openTableDraft() {
        if (busy || selection < 0) return;
        const auto table = relations.at(static_cast<size_t>(selection));
        execute(uri, [table](Database& db) {
            Result result;
            result.rows.push_back({Database::tableDraft(table, db.readableProjection(table))});
            return result;
        }, [this, table](Result result) {
            switchHome(false);
            addTab(SQLDraft{table.name, result.rows.front().front()});
            gtk_label_set_text(GTK_LABEL(status), "Table query opened as a draft.");
        });
    }

    void openReferences(std::optional<size_t> row = {}, std::optional<std::string> column = {}) {
        const auto targetRow = row.value_or(selectedRow);
        if (busy || !resultRelation || targetRow >= displayed.rows.size()) return;
        auto relation = *resultRelation;
        auto values = displayed.rowTextValues(targetRow);
        execute(uri, [relation, values = std::move(values), column](Database& db) { return db.referenceDrafts(relation, values, column); },
            [this, oneColumn = column.has_value()](Result choices) {
                if (choices.rows.empty()) {
                    gtk_label_set_text(GTK_LABEL(status), oneColumn ? "No readable foreign keys use this column." :
                        "No readable outgoing foreign keys on this table.");
                    return;
                }
                const auto indices = std::views::iota(size_t{0}, choices.rows.size());
                if (!choices.truncated && std::ranges::all_of(indices, [&](size_t row) { return choices.isNull(row, 2); })) {
                    gtk_label_set_text(GTK_LABEL(status), "This row has NULL values in its outgoing foreign keys.");
                    return;
                }
                showReferencePicker(choices);
            }, std::nullopt, std::make_shared<SQLCancellation>(SQLCancellation::Kind::read));
    }

    GtkWidget* showReferencePicker(const Result& choices) {
        auto modal = queryWindow("Follow foreign key", 550, 320);
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(body, 16);
        gtk_window_set_child(GTK_WINDOW(modal), body);
        if (choices.truncated) gtk_box_append(GTK_BOX(body), label("Showing the first 100 foreign keys."));
        auto rows = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        for (size_t index = 0; index < choices.rows.size(); ++index) {
            const auto& choice = choices.rows[index];
            auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
            auto description = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
            gtk_box_append(GTK_BOX(description), label(choice[0]));
            auto target = label(choice[1]);
            gtk_widget_add_css_class(target, "dim-label");
            gtk_box_append(GTK_BOX(description), target);
            gtk_widget_set_hexpand(description, true);
            gtk_box_append(GTK_BOX(row), description);
            if (choices.isNull(index, 2)) {
                gtk_box_append(GTK_BOX(row), label("NULL key"));
            } else {
                struct OpenDraft { Workspace* workspace; GtkWindow* window; SQLDraft draft; };
                auto action = new OpenDraft{this, GTK_WINDOW(modal), {"Reference / " + choice[1], choice[2]}};
                auto open = gtk_button_new_with_label("Open SQL draft");
                g_signal_connect_data(open, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
                    const auto action = *static_cast<OpenDraft*>(data);
                    gtk_window_destroy(action.window);
                    action.workspace->addTab(action.draft);
                    gtk_label_set_text(GTK_LABEL(action.workspace->status), "Foreign-key lookup opened as a draft.");
                }), action, +[](gpointer data, GClosure*) { delete static_cast<OpenDraft*>(data); }, G_CONNECT_DEFAULT);
                gtk_box_append(GTK_BOX(row), open);
            }
            gtk_box_append(GTK_BOX(rows), row);
        }
        gtk_box_append(GTK_BOX(body), scroller(rows));
        auto close = gtk_button_new_with_label("Close");
        gtk_widget_set_halign(close, GTK_ALIGN_END);
        g_signal_connect_swapped(close, "clicked", G_CALLBACK(gtk_window_destroy), modal);
        gtk_box_append(GTK_BOX(body), close);
        gtk_window_present(GTK_WINDOW(modal));
        return modal;
    }

    GtkWidget* showRelationships(const Relation& focus, bool wholeSchema, const RelationshipGraph& graph) {
        auto modal = queryWindow("Relationships", 820, 540);
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(body, 16);
        gtk_window_set_child(GTK_WINDOW(modal), body);
        auto toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        auto heading = label(wholeSchema ? focus.schema + " schema" : focus.schema + "." + focus.name);
        gtk_widget_add_css_class(heading, "title-2");
        gtk_widget_set_hexpand(heading, true);
        gtk_box_append(GTK_BOX(toolbar), heading);
        auto scope = gtk_button_new_with_label(wholeSchema ? "Show selected table" : "Show schema");
        struct ScopeAction { Workspace* workspace; GtkWindow* modal; bool schema; };
        auto scopeAction = new ScopeAction{this, GTK_WINDOW(modal), !wholeSchema};
        g_signal_connect_data(scope, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            const auto action = *static_cast<ScopeAction*>(data);
            gtk_window_destroy(action.modal);
            action.workspace->openRelationships(action.schema);
        }), scopeAction, +[](gpointer data, GClosure*) { delete static_cast<ScopeAction*>(data); }, G_CONNECT_DEFAULT);
        gtk_box_append(GTK_BOX(toolbar), scope);
        auto zoom = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.75, 1.4, 0.05);
        gtk_range_set_value(GTK_RANGE(zoom), 1.0);
        gtk_widget_set_size_request(zoom, 110, -1);
        gtk_accessible_update_property(GTK_ACCESSIBLE(zoom), GTK_ACCESSIBLE_PROPERTY_LABEL, "Zoom", -1);
        gtk_box_append(GTK_BOX(toolbar), zoom);
        gtk_box_append(GTK_BOX(body), toolbar);

        auto diagram = new RelationshipDiagram;
        diagram->scale = zoom;
        g_object_set_data(G_OBJECT(modal), "relationship-diagram", diagram);
        diagram->addTable(focus);
        for (const auto& link : graph.links)
            diagram->edges.push_back({diagram->addTable(link.source), diagram->addTable(link.target)});
        auto overlay = gtk_overlay_new();
        diagram->canvas = gtk_drawing_area_new();
        gtk_overlay_set_child(GTK_OVERLAY(overlay), diagram->canvas);
        gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(diagram->canvas),
            +[](GtkDrawingArea* area, cairo_t* cr, int, int, gpointer data) {
                static_cast<RelationshipDiagram*>(data)->draw(GTK_WIDGET(area), cr);
            }, diagram, +[](gpointer data) { delete static_cast<RelationshipDiagram*>(data); });
        diagram->fixed = gtk_fixed_new();
        gtk_overlay_add_overlay(GTK_OVERLAY(overlay), diagram->fixed);
        gtk_accessible_update_property(GTK_ACCESSIBLE(overlay), GTK_ACCESSIBLE_PROPERTY_LABEL, "Foreign key map", -1);
        struct OpenAction { Workspace* workspace; GtkWindow* modal; Relation table; };
        for (const auto& table : diagram->tables) {
            auto card = gtk_button_new();
            auto name = label(table.schema + "." + table.name);
            gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
            gtk_label_set_max_width_chars(GTK_LABEL(name), 14);
            gtk_button_set_child(GTK_BUTTON(card), name);
            const auto hint = "Browse rows in " + table.schema + "." + table.name;
            gtk_widget_set_tooltip_text(card, hint.c_str());
            gtk_accessible_update_property(GTK_ACCESSIBLE(card), GTK_ACCESSIBLE_PROPERTY_LABEL, hint.c_str(), -1);
            if (diagram->cards.empty()) gtk_widget_add_css_class(card, "suggested-action");
            auto action = new OpenAction{this, GTK_WINDOW(modal), table};
            g_signal_connect_data(card, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
                const auto action = *static_cast<OpenAction*>(data);
                gtk_window_destroy(action.modal);
                action.workspace->openRelationshipTable(action.table);
            }), action, +[](gpointer data, GClosure*) { delete static_cast<OpenAction*>(data); }, G_CONNECT_DEFAULT);
            diagram->cards.push_back(card);
            gtk_fixed_put(GTK_FIXED(diagram->fixed), card, 0, 0);
        }
        diagram->resize(1.0);
        g_signal_connect(zoom, "value-changed", G_CALLBACK(+[](GtkRange* range, gpointer data) {
            static_cast<RelationshipDiagram*>(data)->resize(gtk_range_get_value(range));
        }), diagram);
        gtk_box_append(GTK_BOX(body), scroller(overlay));

        const auto notice = graph.truncated ? "Showing the first 40 foreign keys." : graph.links.empty()
            ? "No visible declared foreign keys in this scope."
            : "Arrows point to referenced tables. Select a table to browse its rows.";
        gtk_box_append(GTK_BOX(body), label(notice));
        if (!graph.links.empty()) {
            auto keys = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
            for (const auto& link : graph.links) {
                auto description = label(link.name + "  ·  " + link.source.schema + "." + link.source.name + " (" +
                    link.sourceColumns + ") → " + link.target.schema + "." + link.target.name + " (" + link.targetColumns + ")");
                gtk_label_set_wrap(GTK_LABEL(description), true);
                gtk_label_set_selectable(GTK_LABEL(description), true);
                gtk_box_append(GTK_BOX(keys), description);
            }
            auto keyScroll = scroller(keys);
            gtk_widget_set_size_request(keyScroll, -1, 128);
            gtk_widget_set_vexpand(keyScroll, false);
            gtk_box_append(GTK_BOX(body), keyScroll);
        }
        gtk_window_present(GTK_WINDOW(modal));
        return modal;
    }

    void queryDetails(bool snippet) {
        auto page = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        if (busy || page < 0) return;
        auto& tab = queryTabs[page];
        std::string sql;
        if (snippet) {
            auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(tab.editor));
            GtkTextIter start, end;
            if (gtk_text_buffer_get_selection_bounds(buffer, &start, &end)) {
                std::unique_ptr<char, decltype(&g_free)> selected(
                    gtk_text_buffer_get_text(buffer, &start, &end, false), g_free);
                sql = selected.get();
            }
            if (SQLLanguage::trim(sql).empty()) sql = editorContents(tab.editor);
            if (SQLLanguage::trim(sql).empty()) {
                gtk_label_set_text(GTK_LABEL(status), "Enter some SQL before saving a snippet.");
                return;
            }
        }
        auto modal = queryWindow(snippet ? "Save to query library" : "Query details", 470, 165);
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(body, 14);
        gtk_window_set_child(GTK_WINDOW(modal), body);
        gtk_box_append(GTK_BOX(body), label(snippet ? "Snippet name" : "Query name"));
        auto name = gtk_entry_new();
        gtk_editable_set_text(GTK_EDITABLE(name), tab.title.c_str());
        gtk_box_append(GTK_BOX(body), name);
        GtkWidget* favorite = nullptr;
        if (!snippet) {
            favorite = gtk_check_button_new_with_label("Favorite this query");
            gtk_check_button_set_active(GTK_CHECK_BUTTON(favorite), tab.favorite);
            gtk_box_append(GTK_BOX(body), favorite);
        }
        auto actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_halign(actions, GTK_ALIGN_END);
        auto cancel = gtk_button_new_with_label("Cancel");
        auto save = gtk_button_new_with_label("Save");
        gtk_widget_add_css_class(save, "suggested-action");
        gtk_box_append(GTK_BOX(actions), cancel);
        gtk_box_append(GTK_BOX(actions), save);
        gtk_box_append(GTK_BOX(body), actions);
        g_signal_connect_swapped(cancel, "clicked", G_CALLBACK(gtk_window_destroy), modal);
        struct Form {
            Workspace* owner;
            GtkWidget *modal, *name, *favorite;
            int page;
            std::string sql;
        };
        auto form = new Form{this, modal, name, favorite, page, std::move(sql)};
        g_signal_connect_data(save, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto form = static_cast<Form*>(data);
            auto name = SQLLanguage::trim(gtk_editable_get_text(GTK_EDITABLE(form->name)));
            if (name.empty()) return;
            auto self = form->owner;
            if (form->favorite) {
                auto& tab = self->queryTabs[form->page];
                tab.title = name;
                tab.favorite = gtk_check_button_get_active(GTK_CHECK_BUTTON(form->favorite));
                auto notebook = GTK_NOTEBOOK(self->notebook);
                auto tabLabel = gtk_notebook_get_tab_label(notebook, gtk_notebook_get_nth_page(notebook, form->page));
                gtk_label_set_text(GTK_LABEL(tabLabel), tabCaption(tab).c_str());
                self->flushDrafts();
            } else {
                self->library.snippets.push_back({name, form->sql});
                if (self->persistLibrary()) gtk_label_set_text(GTK_LABEL(self->status), "Snippet saved locally.");
            }
            gtk_window_destroy(GTK_WINDOW(form->modal));
        }), form, +[](gpointer data, GClosure*) { delete static_cast<Form*>(data); }, G_CONNECT_DEFAULT);
        gtk_window_set_default_widget(GTK_WINDOW(modal), save);
        gtk_entry_set_activates_default(GTK_ENTRY(name), true);
        gtk_window_present(GTK_WINDOW(modal));
    }

    void showQueryLibrary() {
        auto modal = queryWindow("Query library", 650, 410);
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(body, 14);
        gtk_window_set_child(GTK_WINDOW(modal), body);
        auto list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        if (library.snippets.empty()) gtk_box_append(GTK_BOX(list), label("No snippets yet. Save SQL from Query tools."));
        for (size_t index = 0; index < library.snippets.size(); ++index) {
            const auto& snippet = library.snippets[index];
            auto card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
            gtk_box_append(GTK_BOX(card), label(snippet.title));
            auto preview = label(snippet.sql);
            gtk_label_set_wrap(GTK_LABEL(preview), true);
            gtk_label_set_lines(GTK_LABEL(preview), 3);
            gtk_label_set_ellipsize(GTK_LABEL(preview), PANGO_ELLIPSIZE_END);
            gtk_box_append(GTK_BOX(card), preview);
            auto choices = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
            auto open = gtk_button_new_with_label("Open in new tab");
            auto remove = gtk_button_new_with_label("Delete…");
            gtk_box_append(GTK_BOX(choices), open);
            gtk_box_append(GTK_BOX(choices), remove);
            gtk_box_append(GTK_BOX(card), choices);
            gtk_box_append(GTK_BOX(list), card);
            for (auto button : {open, remove}) {
                g_object_set_data(G_OBJECT(button), "index", GSIZE_TO_POINTER(index));
                g_object_set_data(G_OBJECT(button), "modal", modal);
            }
            g_signal_connect(open, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                auto self = static_cast<Workspace*>(data);
                auto index = GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(button), "index"));
                gtk_window_destroy(GTK_WINDOW(g_object_get_data(G_OBJECT(button), "modal")));
                self->switchHome(false);
                self->addTab(self->library.snippets.at(index));
                gtk_widget_grab_focus(self->queryTabs.back().editor);
            }), this);
            g_signal_connect(remove, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                auto self = static_cast<Workspace*>(data);
                auto index = GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(button), "index"));
                auto modal = GTK_WINDOW(g_object_get_data(G_OBJECT(button), "modal"));
                self->confirmSnippetDeletion(index, modal);
            }), this);
        }
        gtk_box_append(GTK_BOX(body), scroller(list));
        auto close = gtk_button_new_with_label("Close");
        gtk_widget_set_halign(close, GTK_ALIGN_END);
        gtk_box_append(GTK_BOX(body), close);
        g_signal_connect_swapped(close, "clicked", G_CALLBACK(gtk_window_destroy), modal);
        gtk_window_present(GTK_WINDOW(modal));
    }

    void confirmSnippetDeletion(size_t index, GtkWindow* modal) {
        auto alert = gtk_alert_dialog_new("%s", "Delete saved snippet?");
        gtk_alert_dialog_set_detail(alert, library.snippets.at(index).title.c_str());
        const char* buttons[] = {"Cancel", "Delete", nullptr};
        gtk_alert_dialog_set_buttons(alert, buttons);
        gtk_alert_dialog_set_cancel_button(alert, 0);
        gtk_alert_dialog_set_default_button(alert, 0);
        struct Deletion {
            Workspace* owner;
            GtkWindow* modal;
            size_t index;
        };
        auto deletion = new Deletion{this, GTK_WINDOW(g_object_ref(modal)), index};
        gtk_alert_dialog_choose(alert, modal, nullptr, +[](GObject* source, GAsyncResult* result, gpointer data) {
            std::unique_ptr<Deletion> deletion(static_cast<Deletion*>(data));
            if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, nullptr) == 1) {
                auto self = deletion->owner;
                self->library.snippets.erase(self->library.snippets.begin() + deletion->index);
                self->persistLibrary();
                gtk_window_destroy(deletion->modal);
                self->showQueryLibrary();
            }
            g_object_unref(deletion->modal);
        }, deletion);
        g_object_unref(alert);
    }
