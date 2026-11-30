// Members of struct Workspace (main.cpp). Included inside the struct body; not compiled on its own.
    void rememberWorkspaceOutput(WorkspaceOutput output) {
        if (activeProfile.empty() || uri.empty() || lastOutput == output) return;
        lastOutput = output;
        queueSave();
    }

    void showTab(size_t index, bool remember = true) {
        if (restoring || index >= queryTabs.size()) return;
        if (remember) rememberWorkspaceOutput(WorkspaceOutput::query);
        auto& tab = queryTabs[index];
        if (pgMode != PgMode::query) setPgMode(PgMode::query);
        showSQLCaret(gtk_text_view_get_buffer(GTK_TEXT_VIEW(tab.editor)));
        if (tab.selectedPlan) {
            show({});
            gtk_label_set_text(GTK_LABEL(title), "Estimated query plan");
            gtk_label_set_text(GTK_LABEL(status), "Query plan ready · planner estimates");
            displayedQueryEditor = tab.editor;
            gtk_widget_set_visible(rowPreview, false);
            auto pane = postgresPlanView(tab.plans[*tab.selectedPlan]);
            gtk_widget_set_vexpand(pane, true);
            gtk_box_append(GTK_BOX(planHost), pane);
            gtk_widget_set_visible(planHost, true);
            showQueryOutputs(tab);
            updateControls();
            return;
        }
        if (tab.selectedResult < tab.batch.size()) {
            auto heading = "Result " + std::to_string(tab.selectedResult + 1) + " of " + std::to_string(tab.batch.size());
            gtk_label_set_text(GTK_LABEL(title), heading.c_str());
            show(tab.batch[tab.selectedResult]);
            displayedQueryEditor = tab.editor;
            const auto& result = tab.batch[tab.selectedResult];
            if (result.committed) {
                auto message = std::string("Committed");
                if (result.affected > 0) message += " · " + std::to_string(result.affected) + " affected";
                if (result.truncated) message += " · preview limited";
                gtk_label_set_text(GTK_LABEL(status), message.c_str());
            }
            showQueryOutputs(tab);
            updateControls();
            return;
        }
        gtk_label_set_text(GTK_LABEL(title), tab.heading.c_str());
        show(tab.result);
        displayedQueryEditor = tab.editor;
        if (tab.result.columns.empty())
            gtk_label_set_text(GTK_LABEL(status), uri.empty() ? "Disconnected" : sessionModeText());
        showQueryOutputs(tab);
        updateControls();
    }

    void showQueryOutputs(const QueryTab& tab) {
        if (tab.batch.size() < 2 && tab.plans.empty()) return;
        updatingResults = true;
        const auto resultCount = std::max<size_t>(1, tab.batch.size());
        const auto picker = GTK_DROP_DOWN(resultPicker);
        auto model = gtk_drop_down_get_model(picker);
        const auto first = tab.batch.empty() ? "Query results" : "Result 1";
        const auto last = tab.plans.empty() ? "Result " + std::to_string(resultCount)
            : "Query plan " + std::to_string(tab.plans.size());
        const auto outputCount = resultCount + tab.plans.size();
        const bool sameModel = GTK_IS_STRING_LIST(model) &&
            g_list_model_get_n_items(model) == outputCount &&
            g_strcmp0(gtk_string_list_get_string(GTK_STRING_LIST(model), 0), first) == 0 &&
            g_strcmp0(gtk_string_list_get_string(GTK_STRING_LIST(model), outputCount - 1), last.c_str()) == 0;
        // Replacing the model inside notify::selected invalidates the picker’s in-flight selection.
        if (!sameModel) {
            auto names = gtk_string_list_new(nullptr);
            if (tab.batch.empty()) gtk_string_list_append(names, first);
            for (size_t i = 0; i < tab.batch.size(); ++i)
                gtk_string_list_append(names, ("Result " + std::to_string(i + 1)).c_str());
            for (size_t i = 0; i < tab.plans.size(); ++i)
                gtk_string_list_append(names, ("Query plan " + std::to_string(i + 1)).c_str());
            gtk_drop_down_set_model(picker, G_LIST_MODEL(names));
            g_object_unref(names);
        }
        const auto selection = tab.selectedPlan ? resultCount + *tab.selectedPlan :
            tab.batch.empty() ? 0 : tab.selectedResult;
        if (gtk_drop_down_get_selected(picker) != selection) gtk_drop_down_set_selected(picker, selection);
        gtk_widget_set_visible(resultPicker, true);
        gtk_widget_set_visible(closePlan, tab.selectedPlan.has_value());
        updatingResults = false;
    }

    void addTab(std::optional<SQLDraft> draft = std::nullopt) {
        if (busy) return;
        auto editor = gtk_text_view_new();
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(editor), true);
        gtk_widget_add_css_class(editor, "sql-editor");
        gtk_text_view_set_top_margin(GTK_TEXT_VIEW(editor), 12);
        gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(editor), 12);
        gtk_text_view_set_left_margin(GTK_TEXT_VIEW(editor), 4);
        // Line numbers in the left gutter (Query.dc.html).
        auto numbers = gtk_label_new("1");
        gtk_widget_add_css_class(numbers, "line-numbers");
        gtk_label_set_xalign(GTK_LABEL(numbers), 1);
        gtk_label_set_yalign(GTK_LABEL(numbers), 0);
        gtk_widget_set_valign(numbers, GTK_ALIGN_START);
        gtk_text_view_set_gutter(GTK_TEXT_VIEW(editor), GTK_TEXT_WINDOW_LEFT, numbers);
        auto keys = gtk_event_controller_key_new();
        gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
        g_signal_connect(keys, "key-pressed", G_CALLBACK(+[](GtkEventControllerKey*, guint key,
                guint, GdkModifierType modifiers, gpointer data) -> gboolean {
            auto self = static_cast<Workspace*>(data);
            const auto control = modifiers & GDK_CONTROL_MASK;
            const auto shift = modifiers & GDK_SHIFT_MASK;
            if (modifiers & (GDK_ALT_MASK | GDK_SUPER_MASK | GDK_META_MASK)) return false;
            if (control && (key == GDK_KEY_Return || key == GDK_KEY_KP_Enter)) { self->query(false, shift); return true; }
            if (control && shift && (key == GDK_KEY_f || key == GDK_KEY_F)) { self->formatSQL(); return true; }
            if (control && !shift && key == GDK_KEY_space) { self->completeSQL(); return true; }
            if (control && !shift && key == GDK_KEY_t) { self->addTab(); return true; }
            if (!control && !shift && key == GDK_KEY_Tab && !self->busy && self->activeEditor()) {
                auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(self->activeEditor()));
                indentSQL(buffer);
                return true;
            }
            return false;
        }), this);
        gtk_widget_add_controller(editor, keys);
        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
        if (draft) gtk_text_buffer_set_text(buffer, draft->sql.c_str(), -1);
        gtk_text_buffer_set_enable_undo(buffer, true);
        auto styles = adw_style_manager_get_default();
        SQLHighlighter::attach(buffer, adw_style_manager_get_dark(styles), adw_style_manager_get_high_contrast(styles));
        g_object_set_data(G_OBJECT(buffer), "line-numbers", numbers);
        const auto number = +[](GtkTextBuffer* buffer) {
            auto gutter = static_cast<GtkWidget*>(g_object_get_data(G_OBJECT(buffer), "line-numbers"));
            std::string text;
            for (int line = 1; line <= gtk_text_buffer_get_line_count(buffer); ++line) text += (line > 1 ? "\n" : "") + std::to_string(line);
            gtk_label_set_text(GTK_LABEL(gutter), text.c_str());
        };
        number(buffer);
        g_signal_connect(buffer, "changed", G_CALLBACK(number), nullptr);
        g_signal_connect(buffer, "changed", G_CALLBACK(+[](GtkTextBuffer* buffer, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            self->refreshSQLCaret(buffer);
            self->queueSave();
        }), this);
        g_signal_connect(buffer, "mark-set", G_CALLBACK(+[](GtkTextBuffer* buffer, GtkTextIter*, GtkTextMark* mark, gpointer data) {
            if (mark == gtk_text_buffer_get_insert(buffer)) static_cast<Workspace*>(data)->refreshSQLCaret(buffer);
        }), this);
        auto queryScroll = scroller(editor);
        gtk_widget_set_size_request(queryScroll, -1, 170);
        gtk_widget_set_vexpand(queryScroll, false);
        queryTabs.push_back({editor, draft ? draft->title : "Query " + std::to_string(nextTab++), {}});
        auto& document = queryTabs.back();
        document.favorite = draft && draft->favorite;
        if (draft) document.charts = std::move(draft->charts);
        // The shell's tab strip shows the tabs; the notebook only holds the editors.
        auto tab = label(tabCaption(document));
        auto index = gtk_notebook_append_page(GTK_NOTEBOOK(notebook), queryScroll, tab);
        gtk_notebook_set_tab_reorderable(GTK_NOTEBOOK(notebook), queryScroll, true);
        gtk_notebook_set_current_page(GTK_NOTEBOOK(notebook), index);
        showSQLCaret(buffer);
        updateControls();
        queueSave();
    }

    void closeTab() {
        if (busy || queryTabs.size() < 2) return;
        auto page = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        if (page < 0) return;
        const auto& tab = queryTabs[page];
        const auto previousClosed = library.closed;
        library.closed.insert(library.closed.begin(), {tab.title, editorContents(tab.editor), tab.favorite, tab.charts});
        if (library.closed.size() > 20) library.closed.pop_back();
        bool saved = persistLibrary();
        if (!saved && workspaceWritable) {
            library.closed = previousClosed;
            gtk_label_set_text(GTK_LABEL(status), "Could not save the closed draft. The tab is still open.");
            return;
        }
        queryTabs.erase(queryTabs.begin() + page);
        gtk_notebook_remove_page(GTK_NOTEBOOK(notebook), page);
        showTab(gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook)));
        queueSave();
        if (!saved) gtk_label_set_text(GTK_LABEL(status), "Closed query is available to reopen this session.");
    }

    void moveActiveTab(int direction) {
        auto tabs = GTK_NOTEBOOK(notebook);
        const auto current = gtk_notebook_get_current_page(tabs);
        const auto destination = current + direction;
        if (busy || current < 0 || destination < 0 || static_cast<size_t>(destination) >= queryTabs.size()) return;
        gtk_notebook_reorder_child(tabs, gtk_notebook_get_nth_page(tabs, current), destination);
    }

    void reopenTab() {
        if (busy || library.closed.empty()) return;
        const auto draft = library.closed.front();
        switchHome(false);
        addTab(draft);
        if (!flushDrafts()) {
            gtk_label_set_text(GTK_LABEL(status), "Draft reopened for this session. A recovery copy remains in recently closed.");
            return;
        }
        library.closed.erase(library.closed.begin());
        if (!persistLibrary()) library.closed.insert(library.closed.begin(), draft);
        updateControls();
    }

    static std::string tabCaption(const QueryTab& tab) {
        return tab.favorite ? "★ " + tab.title : tab.title;
    }

    static std::string editorContents(GtkWidget* editor) {
        return editorContents(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)));
    }

    static void indentSQL(GtkTextBuffer* buffer) {
        gtk_text_buffer_begin_user_action(buffer);
        gtk_text_buffer_delete_selection(buffer, false, true);
        gtk_text_buffer_insert_at_cursor(buffer, "    ", 4);
        gtk_text_buffer_end_user_action(buffer);
    }

    void showSQLCaret(GtkTextBuffer* buffer) const {
        GtkTextIter caret;
        gtk_text_buffer_get_iter_at_mark(buffer, &caret, gtk_text_buffer_get_insert(buffer));
        const auto report = "Ln " + std::to_string(gtk_text_iter_get_line(&caret) + 1) +
            ", Col " + std::to_string(gtk_text_iter_get_line_offset(&caret) + 1) + " · PostgreSQL · UTF-8";
        gtk_label_set_text(GTK_LABEL(queryCaret), report.c_str());
    }

    void refreshSQLCaret(GtkTextBuffer* buffer) {
        auto editor = activeEditor();
        if (editor && gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)) == buffer) showSQLCaret(buffer);
    }

    static std::string editorContents(GtkTextBuffer* buffer) {
        GtkTextIter from, to;
        gtk_text_buffer_get_bounds(buffer, &from, &to);
        std::unique_ptr<char, decltype(&g_free)> raw(gtk_text_buffer_get_text(buffer, &from, &to, false), g_free);
        return raw.get();
    }

    void queueSave() {
        if (restoring || !workspaceWritable) return;
        if (pendingSave) g_source_remove(pendingSave);
        pendingSave = g_timeout_add(350, +[](gpointer data) -> gboolean {
            auto self = static_cast<Workspace*>(data);
            self->pendingSave = 0;
            self->flushDrafts();
            return G_SOURCE_REMOVE;
        }, this);
    }

    bool flushDrafts() {
        if (pendingSave) {
            g_source_remove(pendingSave);
            pendingSave = 0;
        }
        if (restoring || !workspaceWritable || queryTabs.empty()) return false;
        try {
            store.saveWorkspace(activeProfile, workspaceSnapshot(history));
            return true;
        } catch (const std::exception& error) {
            gtk_label_set_text(GTK_LABEL(status), error.what());
            return false;
        }
    }

    SQLWorkspace workspaceSnapshot(const std::vector<SQLHistoryEntry>& entries) const {
        SQLWorkspace workspace;
        workspace.selected = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        workspace.nextTitle = nextTab;
        workspace.history = entries;
        if (!activeProfile.empty()) {
            workspace.lastRelation = lastRelation;
            workspace.lastOutput = lastOutput;
        }
        for (const auto& tab : queryTabs)
            workspace.drafts.push_back({tab.title, editorContents(tab.editor), tab.favorite, tab.charts});
        return workspace;
    }

    void restoreDrafts(const std::string& profile) {
        activeProfile = profile;
        workspaceWritable = true;
        std::optional<SQLWorkspace> saved;
        try {
            saved = store.workspace(profile);
        } catch (const std::exception& error) {
            workspaceWritable = false;
            gtk_label_set_text(GTK_LABEL(status), error.what());
        }
        restoreDrafts(saved);
    }

    void restoreDrafts(const std::optional<SQLWorkspace>& saved) {
        restoring = true;
        queryTabs.clear();
        while (gtk_notebook_get_n_pages(GTK_NOTEBOOK(notebook)) != 0)
            gtk_notebook_remove_page(GTK_NOTEBOOK(notebook), 0);
        nextTab = 1;
        history = saved ? saved->history : std::vector<SQLHistoryEntry>{};
        lastRelation = !activeProfile.empty() && saved ? saved->lastRelation : std::nullopt;
        lastOutput = !activeProfile.empty() && saved ? saved->preferredOutput() : WorkspaceOutput::query;
        if (saved && !saved->drafts.empty()) {
            for (const auto& draft : saved->drafts) addTab(draft);
            nextTab = std::max(saved->nextTitle, static_cast<int>(queryTabs.size()) + 1);
            gtk_notebook_set_current_page(GTK_NOTEBOOK(notebook),
                std::clamp(saved->selected, 0, static_cast<int>(queryTabs.size()) - 1));
        } else {
            addTab();
        }
        restoring = false;
    }

    bool persistLibrary() {
        if (!libraryWritable) {
            gtk_label_set_text(GTK_LABEL(status), "The query library is available for this session.");
            return false;
        }
        try {
            store.saveQueryLibrary(library);
            return true;
        } catch (const std::exception& error) {
            gtk_label_set_text(GTK_LABEL(status), error.what());
            return false;
        }
    }

    void loadLibrary() {
        library = {};
        libraryWritable = true;
        try {
            library = store.queryLibrary();
            if (library.closed.size() > 20) library.closed.resize(20);
        } catch (const std::exception& error) {
            libraryWritable = false;
            gtk_label_set_text(GTK_LABEL(status), error.what());
        }
    }
