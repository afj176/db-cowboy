// Members of struct Workspace (main.cpp). Included inside the struct body; not compiled on its own.
    // The status line names the session's real write state instead of always claiming read-only.
    const char* sessionModeText() const {
        const bool sqlWrites = !gtk_check_button_get_active(GTK_CHECK_BUTTON(readOnlySQL));
        if (writeEnabled() || sqlWrites) return "PostgreSQL  ·  Writes require review";
        return "PostgreSQL  ·  Read-only";
    }

    bool writeEnabled() const {
        return gtk_check_button_get_active(GTK_CHECK_BUTTON(writeToggle));
    }

    bool changeGranted(ChangeKind kind) const {
        if (!displayed.rowEditAccess) return true;
        switch (kind) {
            case ChangeKind::insert: return displayed.rowEditAccess->insert;
            case ChangeKind::update: return displayed.rowEditAccess->update;
            case ChangeKind::remove: return displayed.rowEditAccess->remove;
        }
        return false;
    }

    static const char* kindName(ChangeKind kind) {
        if (kind == ChangeKind::insert) return "Insert";
        if (kind == ChangeKind::update) return "Update";
        return "Delete";
    }

    RowChange changeForRow(size_t row, ChangeKind kind) const {
        RowChange change{*resultRelation, kind, displayed.snapshots.at(row), "{}"};
        change.rowSnapshot.emplace();
        for (size_t column = 0; column < displayed.columns.size(); ++column) {
            change.rowSnapshot->push_back({displayed.columns[column], displayed.isNull(row, column) ?
                std::nullopt : std::optional(displayed.rows[row][column])});
        }
        for (const auto& name : displayed.primaryKey) {
            auto key = std::ranges::find(*change.rowSnapshot, name, &RowFieldValue::name);
            if (key != change.rowSnapshot->end()) change.targetKey.push_back(*key);
        }
        return change;
    }

    bool alreadyStaged(const RowChange& change) const {
        return std::ranges::any_of(pending, [&](const auto& old) { return old.targetsSameRow(change); });
    }

    std::vector<RowChange> deletionsToStage() const {
        std::vector<RowChange> changes;
        if (!resultRelation || !resultRelation->keyed || !changeGranted(ChangeKind::remove)) return changes;
        for (auto row : visibleResultRows) {
            if (row >= displayed.snapshots.size() || (checkedRows.empty() ? row != selectedRow : !checkedRows.contains(row)))
                continue;
            auto change = changeForRow(row, ChangeKind::remove);
            if (!alreadyStaged(change)) changes.push_back(std::move(change));
        }
        return changes;
    }

    void stage(ChangeKind kind) {
        if (!writeEnabled() || busy || !resultRelation || !resultRelation->editable() || !changeGranted(kind)) return;
        if (kind == ChangeKind::remove) {
            auto changes = deletionsToStage();
            if (changes.empty()) {
                gtk_label_set_text(GTK_LABEL(status), "The selected rows already have staged changes.");
                return;
            }
            showDeletionDraft(std::move(changes));
            return;
        }
        RowChange change{*resultRelation, kind, "", "{}"};
        std::map<std::string, std::string> original;
        if (kind == ChangeKind::update) {
            if (!resultRelation->keyed || selectedRow >= displayed.snapshots.size() ||
                    std::ranges::find(visibleResultRows, selectedRow) == visibleResultRows.end()) return;
            change = changeForRow(selectedRow, kind);
            if (alreadyStaged(change)) {
                gtk_label_set_text(GTK_LABEL(status), "This row already has a staged change.");
                return;
            }
            for (const auto& field : *change.rowSnapshot)
                if (field.text) original.emplace(field.name, *field.text);
        }
        auto fields = std::make_shared<std::vector<RowEditorColumn>>();
        const auto relation = change.relation;
        execute(uri, [fields, relation, kind](Database& db) {
            *fields = db.editableColumns(relation, kind == ChangeKind::insert);
            return Result{};
        }, [this, fields, change = std::move(change), original = std::move(original)](Result) mutable {
            showRowEditor(std::move(change), *fields, original);
            gtk_label_set_text(GTK_LABEL(status), "Review the column values before staging.");
        });
    }

    GtkWidget* showDeletionDraft(std::vector<RowChange> changes) {
        const auto count = changes.size();
        const auto heading = count == 1 ? "Stage row deletion" : "Stage " + std::to_string(count) + " row deletions";
        auto dialog = GTK_WINDOW(queryWindow(heading.c_str(), 580, 365));
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(body, 14);
        gtk_window_set_child(dialog, body);
        auto title = label(heading);
        gtk_widget_add_css_class(title, "title-2");
        gtk_box_append(GTK_BOX(body), title);
        gtk_box_append(GTK_BOX(body), label("The selected rows will be added to the batch for review."));
        auto rows = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        for (const auto& change : changes) {
            auto row = label(change.original);
            gtk_label_set_wrap(GTK_LABEL(row), true);
            gtk_label_set_selectable(GTK_LABEL(row), true);
            gtk_widget_add_css_class(row, "monospace");
            gtk_box_append(GTK_BOX(rows), row);
        }
        gtk_box_append(GTK_BOX(body), scroller(rows));
        auto footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_halign(footer, GTK_ALIGN_END);
        actionButton(footer, "Cancel", [dialog] { gtk_window_destroy(dialog); });
        auto confirm = actionButton(footer, "Stage deletions", [this, dialog, changes = std::move(changes)] {
            pending.insert(pending.end(), changes.begin(), changes.end());
            checkedRows.clear();
            gtk_window_destroy(dialog);
            renderResult();
            const auto message = changes.size() == 1 ? "One deletion staged for review" :
                std::to_string(changes.size()) + " deletions staged for review";
            gtk_label_set_text(GTK_LABEL(status), message.c_str());
        });
        gtk_widget_add_css_class(confirm, "suggested-action");
        gtk_box_append(GTK_BOX(body), footer);
        gtk_window_present(dialog);
        return GTK_WIDGET(dialog);
    }

    GtkWidget* showRowEditor(RowChange change, const std::vector<RowEditorColumn>& columns,
                             const std::map<std::string, std::string>& original) {
        auto heading = std::string(kindName(change.kind)) + " · " + change.relation.schema + "." + change.relation.name;
        auto dialog = GTK_WINDOW(queryWindow(heading.c_str(), 620, 535));
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(body, 14);
        gtk_window_set_child(dialog, body);
        auto title = label(heading);
        gtk_widget_add_css_class(title, "title-2");
        gtk_box_append(GTK_BOX(body), title);
        gtk_box_append(GTK_BOX(body), label("Stage this change for review before writing it to PostgreSQL."));
        struct Field {
            RowEditorColumn column;
            std::optional<std::string> original;
            GtkWidget *mode, *input;
        };
        std::vector<Field> fields;
        const auto insert = change.kind == ChangeKind::insert;
        if (columns.empty()) {
            gtk_box_append(GTK_BOX(body), label(insert ? "The row will use the table's defaults." :
                "This table has no editable columns outside its primary key."));
        } else {
            auto form = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
            for (const auto& column : columns) {
                auto metadata = label(column.name + " · " + column.type +
                    (column.nullable ? "" : " · Required") + (column.hasDefault ? " · Has a default" : ""));
                gtk_label_set_wrap(GTK_LABEL(metadata), true);
                gtk_widget_add_css_class(metadata, "heading");
                gtk_box_append(GTK_BOX(form), metadata);
                auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
                const char* modes[] = {insert ? "Use default" : "Keep original",
                    column.nullable ? "SQL NULL" : "Set value", column.nullable ? "Set value" : nullptr, nullptr};
                auto mode = gtk_drop_down_new_from_strings(modes);
                gtk_accessible_update_property(GTK_ACCESSIBLE(mode), GTK_ACCESSIBLE_PROPERTY_LABEL,
                    (column.name + " input mode").c_str(), -1);
                gtk_box_append(GTK_BOX(row), mode);
                const auto found = original.find(column.name);
                std::optional<std::string> value = found == original.end() ? std::nullopt : std::optional(found->second);
                auto input = gtk_text_view_new();
                gtk_text_view_set_monospace(GTK_TEXT_VIEW(input), true);
                gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(input), GTK_WRAP_WORD_CHAR);
                gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input)), value ? value->c_str() : "", -1);
                gtk_accessible_update_property(GTK_ACCESSIBLE(input), GTK_ACCESSIBLE_PROPERTY_LABEL, (column.name + " value").c_str(), -1);
                if (!insert && !value) gtk_widget_set_tooltip_text(input, "Original value is SQL NULL");
                auto inputScroll = gtk_scrolled_window_new();
                gtk_widget_set_hexpand(inputScroll, true);
                gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(inputScroll), 46);
                gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(inputScroll), input);
                gtk_widget_set_sensitive(input, false);
                g_signal_connect(mode, "notify::selected", G_CALLBACK(+[](GObject* source, GParamSpec*, gpointer data) {
                    auto dropDown = GTK_DROP_DOWN(source);
                    const auto count = g_list_model_get_n_items(gtk_drop_down_get_model(dropDown));
                    gtk_widget_set_sensitive(GTK_WIDGET(data), gtk_drop_down_get_selected(dropDown) == count - 1);
                }), input);
                gtk_box_append(GTK_BOX(row), inputScroll);
                gtk_box_append(GTK_BOX(form), row);
                fields.push_back({column, std::move(value), mode, input});
            }
            gtk_box_append(GTK_BOX(body), scroller(form));
        }
        auto error = label("");
        gtk_widget_add_css_class(error, "error");
        gtk_box_append(GTK_BOX(body), error);
        auto footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_halign(footer, GTK_ALIGN_END);
        actionButton(footer, "Cancel", [dialog] { gtk_window_destroy(dialog); });
        const auto canStage = change.kind != ChangeKind::update || !fields.empty();
        const auto stageLabel = "Stage " + std::string(kindName(change.kind));
        auto stage = actionButton(footer, stageLabel, [this, dialog, error, change = std::move(change),
                                  fields = std::move(fields), insert]() mutable {
            std::vector<RowFieldValue> values;
            for (const auto& field : fields) {
                const auto mode = gtk_drop_down_get_selected(GTK_DROP_DOWN(field.mode));
                if (!mode) continue;
                const auto value = field.column.nullable && mode == 1 ? std::nullopt :
                    std::optional(editorContents(field.input));
                if (insert || value != field.original) values.push_back({field.column.name, value});
            }
            if (!insert && values.empty()) {
                gtk_label_set_text(GTK_LABEL(error), "There are no changed column values to stage.");
                return;
            }
            change.textValues = std::move(values);
            pending.push_back(std::move(change));
            gtk_window_destroy(dialog);
            updateControls();
            gtk_label_set_text(GTK_LABEL(status), "Change staged");
        });
        gtk_widget_set_sensitive(stage, canStage);
        gtk_widget_add_css_class(stage, "suggested-action");
        gtk_box_append(GTK_BOX(body), footer);
        gtk_window_present(dialog);
        return GTK_WIDGET(dialog);
    }

    bool stagedTargetUnavailable() const {
        return std::ranges::any_of(pending, [&](const RowChange& change) {
            return !change.relation.objectId.empty() && std::ranges::find(relations, change.relation) == relations.end();
        });
    }

    void applyPending() {
        if (pending.empty() || busy || !writeEnabled() || stagedTargetUnavailable()) return;
        auto batch = pending;
        auto cancellation = std::make_shared<SQLCancellation>(SQLCancellation::Kind::stagedChanges);
        const auto browsing = resultRelation && selection >= 0 && *resultRelation == relations.at(static_cast<size_t>(selection));
        const auto relation = browsing ? resultRelation : std::nullopt;
        perform(uri, [this, batch, cancellation](const auto& address, const auto& credential) {
            Database::apply(address, credential, batch, cancellation.get(), [this, cancellation] {
                showCommitInProgress(cancellation, "Committing staged changes…");
            });
            return Result{};
        }, [this, count = batch.size(), relation](Result) {
            pending.clear();
            reloadCommittedRows(count, relation);
        }, password, "Applying staged changes…", cancellation);
    }

    void showCommitInProgress(const std::shared_ptr<SQLCancellation>& cancellation, const char* message) {
        struct CommitNotice { Workspace* workspace; std::shared_ptr<SQLCancellation> token; const char* message; };
        g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, +[](gpointer data) -> gboolean {
            auto& notice = *static_cast<CommitNotice*>(data);
            auto self = notice.workspace;
            if (!self->closing && self->sqlCancellation == notice.token) {
                self->sqlCancellation.reset();
                self->updateControls();
                gtk_label_set_text(GTK_LABEL(self->status), notice.message);
            }
            return G_SOURCE_REMOVE;
        }, new CommitNotice{this, cancellation, message}, +[](gpointer data) { delete static_cast<CommitNotice*>(data); });
    }

    void reloadCommittedRows(size_t count, std::optional<Relation> relation) {
        const auto committed = "Committed " + std::to_string(count) + " staged changes.";
        if (!relation) {
            show({});
            gtk_label_set_text(GTK_LABEL(status), committed.c_str());
            return;
        }
        auto index = std::make_shared<size_t>(tablePage);
        auto warning = std::make_shared<std::string>();
        perform(uri, [relation, index, warning](const auto& address, const auto& credential) {
            try {
                auto db = Database(address, credential);
                auto rows = db.browse(*relation, *index);
                if (*index > 0 && rows.rows.empty()) {
                    *index = 0;
                    return db.browse(*relation);
                }
                return rows;
            } catch (const std::exception& error) {
                *warning = error.what();
            }
            return Result{};
        }, [this, committed, relation, index, warning](Result rows) {
            if (warning->empty()) {
                tablePage = *index;
                show(std::move(rows), relation);
                auto pageText = "Page " + std::to_string(tablePage + 1) + " · " + std::to_string(displayed.rows.size()) + " rows";
                gtk_label_set_text(GTK_LABEL(pageSummary), pageText.c_str());
            } else {
                show({});
            }
            auto message = warning->empty() ? committed : committed + " Could not reload rows. " + *warning;
            gtk_label_set_text(GTK_LABEL(status), message.c_str());
        }, password, "Reloading committed rows…");
    }

    GtkWindow* review() {
        if (pending.empty() || busy) return nullptr;
        auto dialog = GTK_WINDOW(queryWindow("Review changes", 660, 455));
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(body, 14);
        gtk_window_set_child(dialog, body);
        auto title = label("Review changes");
        gtk_widget_add_css_class(title, "title-2");
        auto titleRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_box_append(GTK_BOX(titleRow), rowdyArt("06-review-changes", 48));
        gtk_box_append(GTK_BOX(titleRow), title);
        gtk_box_append(GTK_BOX(body), titleRow);
        auto target = std::string(gtk_label_get_text(GTK_LABEL(endpoint)));
        if (activeProduction) target = "Production connection\n" + target;
        const bool unavailable = stagedTargetUnavailable();
        const bool canApply = writeEnabled() && !unavailable;
        gtk_box_append(GTK_BOX(body), label(target + (unavailable
            ? "\nA staged table changed or is no longer visible. Remove changes for that table to apply the remaining batch."
            : canApply ? "\nPostgreSQL applies this batch in one transaction. A conflict rolls back the batch."
            : "\nYou can inspect or remove staged changes. Close this review and enable row edits to apply them.")));
        gtk_box_append(GTK_BOX(body), label(RowChange::batchSummary(pending)));
        auto list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        for (size_t index = 0; index < pending.size(); ++index) {
            const auto& change = pending[index];
            auto heading = std::string(kindName(change.kind)) + " · " + change.relation.schema + "." + change.relation.name;
            if (change.kind != ChangeKind::remove) heading += "\n" + change.reviewValues();
            auto text = label(heading);
            gtk_label_set_wrap(GTK_LABEL(text), true);
            gtk_label_set_selectable(GTK_LABEL(text), true);
            gtk_widget_set_hexpand(text, true);
            auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
            gtk_box_append(GTK_BOX(row), text);
            auto remove = actionButton(row, "Remove change", [this, index, dialog] {
                pending.erase(pending.begin() + index);
                gtk_window_destroy(dialog);
                updateControls();
                if (!pending.empty()) review();
                else gtk_label_set_text(GTK_LABEL(status), "Staged changes discarded");
            });
            gtk_widget_set_valign(remove, GTK_ALIGN_START);
            gtk_box_append(GTK_BOX(list), row);
            if (!change.original.empty()) {
                auto original = gtk_expander_new(change.kind == ChangeKind::remove ? "Row to delete" : "Original row");
                auto snapshot = label(change.original);
                gtk_label_set_wrap(GTK_LABEL(snapshot), true);
                gtk_label_set_selectable(GTK_LABEL(snapshot), true);
                gtk_expander_set_child(GTK_EXPANDER(original), snapshot);
                gtk_box_append(GTK_BOX(list), original);
            }
        }
        gtk_box_append(GTK_BOX(body), scroller(list));
        auto confirm = gtk_revealer_new();
        auto confirmActions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_box_append(GTK_BOX(confirmActions), label("Discard all " + std::to_string(pending.size()) + " staged changes?"));
        actionButton(confirmActions, "Cancel", [confirm] { gtk_revealer_set_reveal_child(GTK_REVEALER(confirm), false); });
        auto discard = actionButton(confirmActions, "Discard batch", [this, dialog] {
            gtk_window_destroy(dialog);
            discardPending();
        });
        gtk_widget_add_css_class(discard, "destructive-action");
        gtk_revealer_set_child(GTK_REVEALER(confirm), confirmActions);
        gtk_box_append(GTK_BOX(body), confirm);
        auto footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_halign(footer, GTK_ALIGN_END);
        actionButton(footer, "Close", [dialog] { gtk_window_destroy(dialog); });
        actionButton(footer, "Discard batch…", [confirm] { gtk_revealer_set_reveal_child(GTK_REVEALER(confirm), true); });
        auto apply = actionButton(footer, "Apply " + std::to_string(pending.size()) + (pending.size() == 1 ? " change" : " changes"), [this, dialog] {
            gtk_window_destroy(dialog);
            applyPending();
        });
        gtk_widget_set_sensitive(apply, canApply);
        gtk_widget_add_css_class(apply, "suggested-action");
        gtk_box_append(GTK_BOX(body), footer);
        gtk_window_present(dialog);
        return dialog;
    }

    void discardPending() {
        if (busy || pending.empty()) return;
        pending.clear();
        updateControls();
        gtk_label_set_text(GTK_LABEL(status), "Staged changes discarded");
    }

    GtkWidget* confirmDiscardBatch() {
        if (busy || pending.empty()) return nullptr;
        auto modal = GTK_WINDOW(queryWindow("Discard staged changes?", 440, 150));
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(body, 16);
        gtk_window_set_child(modal, body);
        gtk_box_append(GTK_BOX(body), label("Discard " + std::to_string(pending.size()) + " local changes from this batch?"));
        auto actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_halign(actions, GTK_ALIGN_END);
        auto cancel = actionButton(actions, "Cancel", [modal] { gtk_window_destroy(modal); });
        auto discard = actionButton(actions, "Discard batch", [this, modal] {
            gtk_window_destroy(modal);
            discardPending();
        });
        gtk_widget_add_css_class(discard, "destructive-action");
        gtk_box_append(GTK_BOX(body), actions);
        gtk_window_set_focus(modal, cancel);
        gtk_window_present(modal);
        return GTK_WIDGET(modal);
    }
