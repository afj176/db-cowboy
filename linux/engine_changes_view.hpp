#pragma once

// Staged row edits for an engine workspace (README, MySQL/MariaDB and SQLite rows): the "Enable row edits" toggle on the
// table view, the Insert / Edit / Delete actions, the row dialog, the review window and the apply. The workspace view
// owns one StagedRowEdits, says when a table opens or the connection changes, and supplies the engine's describe,
// capture, statements and apply (engine_changes.hpp). Off, it is exactly the read-only workspace it was.

#include "engine_changes.hpp"
#include "relational_grid.hpp"
#include "ui_helpers.hpp"

#include <gtk/gtk.h>

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class StagedRowEdits {
public:
    using Table = EngineChanges::Table;
    using Change = EngineChanges::Change;
    using Kind = EngineChanges::Kind;
    using Cell = EngineChanges::Cell;

    // The engine, bound to the workspace's current session. Each function runs on a worker thread except statements.
    struct Engine {
        std::string name;  // "MySQL", "MariaDB", "SQLite": "<name> applies the remaining changes in one transaction."
        std::string castNote;  // how typed values become column values, for the row dialog
        std::function<Table(const std::string&, GCancellable*)> describe;
        std::function<Change(const std::string&, Kind, const std::vector<Cell>&, GCancellable*)> capture;
        std::function<std::vector<EngineChanges::Statement>(const Table&, const Change&)> statements;
        std::function<void(const std::vector<Change>&, GCancellable*)> apply;
        // Engines that apply change by change (Cassandra, ScyllaDB): how the review describes applying, in place of "applies
        // the remaining changes in one transaction", and each change's values as the engine writes them. apply throws
        // EngineChanges::PartialApply when it stops part way. Empty for MySQL, MariaDB and SQLite.
        std::string guidance;
        std::function<std::string(const Table&, const Change&)> reviewValues;
    };

    struct Host {
        GtkWindow* window{};
        // The view's one background operation: work(caption, on a worker, then on the main thread). An exception from
        // the worker becomes the view's message and the main-thread part doesn't run.
        std::function<void(const char*, std::function<void(GCancellable*)>, std::function<void()>)> work;
        std::function<bool()> idle;
        std::function<void(const std::string&)> say;
        std::function<std::optional<Engine>()> engine;
        std::function<std::string()> connection;  // host:port/database, or the file's path
        std::function<bool()> production;
        // The grid shows this table's rows (not a query, its columns or another view of it).
        std::function<bool()> showingRows;
        std::function<const Result&()> rows;
        std::function<GtkWidget*()> grid;
        // Reads the table's rows again after a commit, then says the message.
        std::function<void(const std::string&)> reload;
    };

private:
    Host host;
    GtkWidget *bar{}, *toggle{}, *insertButton{}, *editButton{}, *deleteButton{}, *reviewButton{}, *discardButton{}, *summary{}, *reason{};
    std::optional<std::string> table;
    std::optional<Table> info;
    bool describing = false, quiet = false;
    std::vector<Change> pending;
    std::map<std::string, Table> staged;  // each staged table as it was described when its changes were staged
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);

    static void onClick(GtkWidget* button, std::function<void()> action) {
        g_signal_connect_data(button, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            (*static_cast<std::function<void()>*>(data))();
        }), new std::function<void()>(std::move(action)), +[](gpointer data, GClosure*) {
            delete static_cast<std::function<void()>*>(data);
        }, G_CONNECT_DEFAULT);
    }

    static GtkWidget* button(GtkWidget* row, const std::string& caption, std::function<void()> action) {
        auto widget = gtk_button_new_with_label(caption.c_str());
        gtk_box_append(GTK_BOX(row), widget);
        onClick(widget, std::move(action));
        return widget;
    }

    static GtkWidget* text(const std::string& value, bool wrap = true) {
        auto widget = gtk_label_new(value.c_str());
        gtk_label_set_xalign(GTK_LABEL(widget), 0);
        if (wrap) {
            gtk_label_set_wrap(GTK_LABEL(widget), true);
            gtk_label_set_wrap_mode(GTK_LABEL(widget), PANGO_WRAP_WORD_CHAR);
        }
        return widget;
    }

    GtkWindow* dialog(const std::string& title, int width, int height) const {
        auto window = GTK_WINDOW(gtk_window_new());
        gtk_window_set_title(window, title.c_str());
        gtk_window_set_default_size(window, width, height);
        gtk_window_set_transient_for(window, host.window);
        gtk_window_set_destroy_with_parent(window, true);
        gtk_window_set_modal(window, true);
        return window;
    }

    bool idle() const { return host.idle && host.idle(); }

    void say(const std::string& message) const { if (host.say) host.say(message); }

    std::vector<size_t> selectedRows() const {
        if (!host.grid) return {};
        return relationalGridSelection(host.grid());
    }

    // The selected rows' keys, from the snapshots the browse attached.
    std::vector<std::vector<Cell>> selectedKeys(std::string& problem) const {
        std::vector<std::vector<Cell>> keys;
        const auto& rows = host.rows();
        for (auto row : selectedRows()) {
            if (row >= rows.snapshots.size()) { problem = "Show the table's rows again before editing them."; return {}; }
            keys.push_back(Cell::decode(rows.snapshots[row]));
        }
        return keys;
    }

    bool alreadyStaged(const std::string& name, const std::vector<Cell>& key) const {
        return std::ranges::any_of(pending, [&](const Change& change) {
            if (change.kind == Kind::insert || change.table != name || change.key.size() != key.size()) return false;
            for (size_t i = 0; i < key.size(); ++i) if (change.key[i].second != key[i]) return false;
            return true;
        });
    }

    std::string limitReason(size_t adding) const {
        return pending.size() + adding > EngineChanges::batchLimit ?
            "A batch holds at most 1,000 changes. Apply or discard this batch first." : "";
    }

    void describeTable() {
        if (!table || !enabled() || info || describing) return;
        const auto engine = host.engine ? host.engine() : std::nullopt;
        if (!engine) return;
        describing = true;
        refresh();
        auto result = std::make_shared<Table>();
        auto weak = std::weak_ptr<bool>(alive);
        host.work("Checking whether this table can be edited…", [result, engine = *engine, name = *table](GCancellable* cancel) {
            // A table that can't be described can't be edited: the reason is the error.
            try { *result = engine.describe(name, cancel); }
            catch (const std::exception& error) {
                if (cancel && g_cancellable_is_cancelled(cancel)) throw;
                *result = Table{};
                result->name = name;
                result->readOnly = std::string("This table can't be edited: ") + error.what();
            }
        }, [this, weak, result, name = *table] {
            if (!weak.lock()) return;
            describing = false;
            if (table == name && enabled()) info = std::move(*result);
            refresh();
            say(info && info->readOnly.empty() ? "Row edits on for " + name : info ? info->readOnly : "");
        });
    }

public:
    explicit StagedRowEdits(Host host) : host(std::move(host)) {}
    StagedRowEdits(const StagedRowEdits&) = delete;
    StagedRowEdits& operator=(const StagedRowEdits&) = delete;
    ~StagedRowEdits() { *alive = false; }

    // The most recent review window and its apply button, for the checks.
    GtkWidget *reviewWindow{}, *reviewApply{};

    bool enabled() const { return toggle && gtk_check_button_get_active(GTK_CHECK_BUTTON(toggle)); }
    const std::vector<Change>& batch() const { return pending; }
    const std::optional<Table>& described() const { return info; }
    GtkWidget* toggleButton() const { return toggle; }
    GtkWidget* insertAction() const { return insertButton; }
    GtkWidget* editAction() const { return editButton; }
    GtkWidget* deleteAction() const { return deleteButton; }
    GtkWidget* reviewAction() const { return reviewButton; }
    std::string summaryText() const { return gtk_label_get_text(GTK_LABEL(summary)); }

    // The --startup-check: on an open table the toggle starts off with no actions shown; turned on it describes the table
    // and offers the actions; turned off it hides them again. Nothing is staged or applied. wait() waits for the
    // view's operation; message() is the view's latest message.
    bool verifyToggle(const auto& wait, const std::string& name, const std::function<std::string()>& message) {
        if (!table || *table != name || enabled() || gtk_widget_get_visible(insertButton) || !gtk_widget_get_sensitive(toggle) ||
            !gtk_widget_get_visible(bar)) return false;
        gtk_check_button_set_active(GTK_CHECK_BUTTON(toggle), true);
        const bool on = wait() && info && info->keyed() && gtk_widget_get_visible(insertButton) && gtk_widget_get_sensitive(insertButton) &&
            gtk_widget_get_sensitive(editButton) && gtk_widget_get_sensitive(deleteButton) && message() == "Row edits on for " + name;
        gtk_check_button_set_active(GTK_CHECK_BUTTON(toggle), false);
        return on && !info && !gtk_widget_get_visible(insertButton) && pending.empty() &&
            g_strcmp0(gtk_button_get_label(GTK_BUTTON(reviewButton)), "Review changes") == 0;
    }

    GtkWidget* widget() {
        bar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_widget_add_css_class(bar, "staged-changes");
        auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        toggle = gtk_check_button_new_with_label("Enable row edits");
        gtk_widget_set_tooltip_text(toggle, "Stage inserts, edits and deletes for this table, then review them before they are written in one transaction.");
        gtk_box_append(GTK_BOX(row), toggle);
        insertButton = button(row, "Insert row", [this] { stageInsert(); });
        editButton = button(row, "Edit selected row", [this] { stageEdit(); });
        deleteButton = button(row, "Delete selected rows", [this] { stageDelete(); });
        auto spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_set_hexpand(spacer, true);
        gtk_box_append(GTK_BOX(row), spacer);
        discardButton = button(row, "Discard", [this] { confirmDiscard(); });
        reviewButton = button(row, "Review and apply", [this] { review(); });
        gtk_widget_add_css_class(reviewButton, "suggested-action");
        for (auto tool : {insertButton, editButton, deleteButton, discardButton}) gtk_widget_add_css_class(tool, "tool");
        gtk_box_append(GTK_BOX(bar), row);
        summary = text("");
        gtk_widget_add_css_class(summary, "dim-label");
        gtk_box_append(GTK_BOX(bar), summary);
        reason = text("");
        gtk_widget_add_css_class(reason, "note");
        gtk_box_append(GTK_BOX(bar), reason);
        g_signal_connect_swapped(toggle, "toggled", G_CALLBACK(+[](StagedRowEdits* self) {
            if (!self->enabled()) {
                self->info.reset();
                self->describing = false;
            }
            if (self->quiet) return;
            self->refresh();
            self->describeTable();
        }), this);
        refresh();
        return bar;
    }

    // A table opened (or none is selected): edits start off again.
    void tableOpened(const std::optional<std::string>& name) {
        quiet = true;
        gtk_check_button_set_active(GTK_CHECK_BUTTON(toggle), false);
        quiet = false;
        table = name;
        info.reset();
        describing = false;
        refresh();
    }

    // A new connection or file: edits off, and the batch, which belonged to the old one, is dropped.
    void connectionChanged() {
        pending.clear();
        staged.clear();
        tableOpened(std::nullopt);
        if (reviewWindow) gtk_window_destroy(GTK_WINDOW(reviewWindow));
    }

    void refresh() {
        if (!bar) return;
        const bool on = enabled(), ready = on && info && !describing, free = idle();
        const bool rowsShown = host.showingRows && host.showingRows();
        gtk_widget_set_visible(bar, table.has_value() || !pending.empty());
        gtk_widget_set_sensitive(toggle, free && table.has_value());
        for (auto action : {insertButton, editButton, deleteButton}) gtk_widget_set_visible(action, on);
        std::string insertWhy, keyedWhy;
        if (describing || (on && !info)) insertWhy = keyedWhy = "Checking whether this table can be edited…";
        else if (info && !info->readOnly.empty()) insertWhy = keyedWhy = info->readOnly;
        else if (info && !info->keyed()) keyedWhy = info->noKey;
        if (keyedWhy.empty() && !rowsShown) keyedWhy = "Show the table's rows to pick the rows to edit or delete.";
        gtk_widget_set_sensitive(insertButton, free && ready && insertWhy.empty());
        gtk_widget_set_sensitive(editButton, free && ready && keyedWhy.empty());
        gtk_widget_set_sensitive(deleteButton, free && ready && keyedWhy.empty());
        gtk_widget_set_tooltip_text(insertButton, insertWhy.empty() ? "Stage a new row; omitted columns use their defaults." : insertWhy.c_str());
        gtk_widget_set_tooltip_text(editButton, keyedWhy.empty() ? "Stage changed values for the checked row." : keyedWhy.c_str());
        gtk_widget_set_tooltip_text(deleteButton, keyedWhy.empty() ? "Stage the checked rows for deletion." : keyedWhy.c_str());
        gtk_widget_set_visible(reviewButton, !pending.empty());
        gtk_widget_set_visible(discardButton, !pending.empty());
        gtk_widget_set_sensitive(reviewButton, free && !pending.empty());
        gtk_widget_set_sensitive(discardButton, free && !pending.empty());
        gtk_button_set_label(GTK_BUTTON(reviewButton), on ? "Review and apply" : "Review changes");
        gtk_label_set_text(GTK_LABEL(summary), EngineChanges::summary(pending).c_str());
        std::string note;
        if (!on) note = table ? "Read-only. Enable row edits to stage inserts, edits and deletes." : "";
        else if (!insertWhy.empty()) note = insertWhy;
        else if (info) {
            note = info->keyed() ? "Rows are found by " + info->keyDescription + "." : keyedWhy;
            if (const auto generated = info->generatedNote(); !generated.empty()) note += " " + generated;
        }
        gtk_label_set_text(GTK_LABEL(reason), note.c_str());
        gtk_widget_set_visible(reason, !note.empty());
    }

    // ---- Staging

    void stageInsert() {
        if (!enabled() || !info || !info->insertable() || !idle()) return;
        if (const auto full = limitReason(1); !full.empty()) { say(full); return; }
        Change change;
        change.kind = Kind::insert;
        change.table = info->name;
        showRowDialog(*info, std::move(change));
    }

    void stageEdit() {
        if (!enabled() || !info || !info->keyed() || !idle()) return;
        std::string problem;
        const auto keys = selectedKeys(problem);
        if (!problem.empty()) { say(problem); return; }
        if (keys.size() != 1) { say(keys.empty() ? "Check a row to edit." : "Check one row to edit; edits are staged a row at a time."); return; }
        if (alreadyStaged(info->name, keys[0])) { say("This row already has a pending edit or deletion. Apply or discard that batch first."); return; }
        if (const auto full = limitReason(1); !full.empty()) { say(full); return; }
        const auto engine = host.engine();
        if (!engine) return;
        auto change = std::make_shared<Change>();
        auto weak = std::weak_ptr<bool>(alive);
        host.work("Reading the row to edit…", [change, engine = *engine, name = info->name, key = keys[0]](GCancellable* cancel) {
            *change = engine.capture(name, Kind::update, key, cancel);
        }, [this, weak, change, table = *info] {
            if (!weak.lock()) return;
            showRowDialog(table, std::move(*change));
            say("Review the column values before staging.");
        });
    }

    void stageDelete() {
        if (!enabled() || !info || !info->keyed() || !idle()) return;
        std::string problem;
        auto keys = selectedKeys(problem);
        if (!problem.empty()) { say(problem); return; }
        if (keys.empty()) { say("Check the rows to delete."); return; }
        std::erase_if(keys, [&](const auto& key) { return alreadyStaged(info->name, key); });
        if (keys.empty()) { say("The checked rows already have pending changes."); return; }
        if (const auto full = limitReason(keys.size()); !full.empty()) { say(full); return; }
        const auto engine = host.engine();
        if (!engine) return;
        auto changes = std::make_shared<std::vector<Change>>();
        auto weak = std::weak_ptr<bool>(alive);
        host.work("Reading the rows to delete…", [changes, engine = *engine, name = info->name, keys](GCancellable* cancel) {
            for (const auto& key : keys) changes->push_back(engine.capture(name, Kind::remove, key, cancel));
        }, [this, weak, changes, table = *info] {
            if (!weak.lock()) return;
            staged[table.name] = table;
            for (auto& change : *changes) pending.push_back(std::move(change));
            refresh();
            say(std::to_string(changes->size()) + (changes->size() == 1 ? " row deletion staged" : " row deletions staged") + " · nothing has been written yet");
        });
    }

    // The row dialog: each assignable column with its type, whether it is required or has a default, and how to fill it.
    GtkWidget* showRowDialog(const Table& described, Change change) {
        const bool insert = change.kind == Kind::insert;
        const auto engine = host.engine();
        if (!engine) return nullptr;
        const auto heading = insert ? "Insert into " + described.name : "Edit row / " + described.name;
        auto window = dialog(heading, 640, 560);
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(body, 14);
        gtk_window_set_child(window, body);
        auto title = text(heading);
        gtk_widget_add_css_class(title, "title-2");
        gtk_box_append(GTK_BOX(body), title);
        auto note = text("This stages the change locally. Nothing is written until you review and apply. " + engine->castNote +
            (insert ? " Omitted insert fields use their database defaults." : ""));
        gtk_widget_add_css_class(note, "dim-label");
        gtk_box_append(GTK_BOX(body), note);
        struct Field { EngineChanges::Column column; std::optional<std::string> original; GtkWidget *mode, *input; };
        auto fields = std::make_shared<std::vector<Field>>();
        const auto columns = described.assignable(change.kind);
        auto form = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        for (const auto& column : columns) {
            std::optional<std::string> original;
            if (!insert) {
                const auto cell = change.originalValue(column.name);
                if (cell && cell->type != Cell::Type::null) original = cell->type == Cell::Type::text ? cell->bytes : cell->display();
            }
            auto facts = text(column.facts());
            gtk_widget_add_css_class(facts, "heading");
            gtk_box_append(GTK_BOX(form), facts);
            auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
            const char* modes[] = {insert ? "Use default / omit" : "Keep original", column.nullable ? "SQL NULL" : "Set value",
                column.nullable ? "Set value" : nullptr, nullptr};
            auto mode = gtk_drop_down_new_from_strings(modes);
            gtk_accessible_update_property(GTK_ACCESSIBLE(mode), GTK_ACCESSIBLE_PROPERTY_LABEL, (column.name + " · how to fill").c_str(), -1);
            gtk_box_append(GTK_BOX(row), mode);
            auto input = gtk_text_view_new();
            gtk_text_view_set_monospace(GTK_TEXT_VIEW(input), true);
            gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(input), GTK_WRAP_WORD_CHAR);
            gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input)), original ? original->c_str() : "", -1);
            gtk_accessible_update_property(GTK_ACCESSIBLE(input), GTK_ACCESSIBLE_PROPERTY_LABEL, (column.name + " · value").c_str(), -1);
            if (!insert && !original) gtk_widget_set_tooltip_text(input, "Original value is SQL NULL");
            gtk_widget_set_sensitive(input, false);
            auto scroll = gtk_scrolled_window_new();
            gtk_widget_set_hexpand(scroll, true);
            gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 46);
            gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), input);
            g_signal_connect(mode, "notify::selected", G_CALLBACK(+[](GObject* source, GParamSpec*, gpointer data) {
                auto dropDown = GTK_DROP_DOWN(source);
                const auto count = g_list_model_get_n_items(gtk_drop_down_get_model(dropDown));
                gtk_widget_set_sensitive(GTK_WIDGET(data), gtk_drop_down_get_selected(dropDown) == count - 1);
            }), input);
            gtk_box_append(GTK_BOX(row), scroll);
            gtk_box_append(GTK_BOX(form), row);
            fields->push_back({column, original, mode, input});
        }
        if (columns.empty())
            gtk_box_append(GTK_BOX(form), text(insert ? "The row will use the table's defaults." : "This table has no editable columns outside its key."));
        if (const auto generated = described.generatedNote(); !generated.empty()) {
            auto skipped = text(generated);
            gtk_widget_add_css_class(skipped, "dim-label");
            gtk_box_append(GTK_BOX(form), skipped);
        }
        gtk_box_append(GTK_BOX(body), scroller(form));
        auto error = text("");
        gtk_widget_add_css_class(error, "error");
        gtk_box_append(GTK_BOX(body), error);
        auto footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_halign(footer, GTK_ALIGN_END);
        button(footer, "Cancel", [window] { gtk_window_destroy(window); });
        auto stage = button(footer, insert ? "Stage insert" : "Stage changes", [this, window, error, fields, described, change, insert, engine = *engine]() mutable {
            change.values.clear();
            for (const auto& field : *fields) {
                const auto mode = gtk_drop_down_get_selected(GTK_DROP_DOWN(field.mode));
                if (mode == 0) continue;
                std::optional<std::string> value;
                if (!(field.column.nullable && mode == 1)) {
                    auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(field.input));
                    GtkTextIter start, end;
                    gtk_text_buffer_get_bounds(buffer, &start, &end);
                    std::unique_ptr<char, decltype(&g_free)> typed(gtk_text_buffer_get_text(buffer, &start, &end, false), g_free);
                    value = typed.get();
                }
                const bool same = value && field.original && (field.column.binary ?
                    g_ascii_strcasecmp(value->c_str(), field.original->c_str()) == 0 : *value == *field.original);
                if (insert || !(same || (!value && !field.original))) change.values.push_back({field.column.name, value});
            }
            if (!insert && change.values.empty()) {
                gtk_label_set_text(GTK_LABEL(error), "No changed values to stage.");
                return;
            }
            if (const auto full = limitReason(1); !full.empty()) { gtk_label_set_text(GTK_LABEL(error), full.c_str()); return; }
            if (!insert && alreadyStaged(change.table, [&] { std::vector<Cell> key; for (const auto& [_, cell] : change.key) key.push_back(cell); return key; }())) {
                gtk_label_set_text(GTK_LABEL(error), "This row already has a pending edit or deletion. Apply or discard that batch first.");
                return;
            }
            try { engine.statements(described, change); }
            catch (const std::exception& problem) {
                gtk_label_set_text(GTK_LABEL(error), problem.what());
                return;
            }
            staged[described.name] = described;
            pending.push_back(change);
            gtk_window_destroy(window);
            refresh();
            say("Changes staged locally · review and apply to commit");
        });
        gtk_widget_add_css_class(stage, "suggested-action");
        gtk_box_append(GTK_BOX(body), footer);
        gtk_window_present(window);
        return GTK_WIDGET(window);
    }

    // ---- Review, discard and apply

    std::vector<EngineChanges::Statement> statementsFor(const Change& change, std::string& problem) const {
        const auto engine = host.engine ? host.engine() : std::nullopt;
        const auto known = staged.find(change.table);
        if (!engine || known == staged.end()) { problem = "Connect again to see the statements."; return {}; }
        try { return engine->statements(known->second, change); }
        catch (const std::exception& error) { problem = error.what(); return {}; }
    }

    GtkWidget* review() {
        if (pending.empty() || !idle()) return nullptr;
        if (reviewWindow) gtk_window_destroy(GTK_WINDOW(reviewWindow));
        const auto engine = host.engine ? host.engine() : std::nullopt;
        auto window = dialog("Review staged changes", 860, 560);
        reviewWindow = GTK_WIDGET(window);
        g_object_add_weak_pointer(G_OBJECT(window), reinterpret_cast<gpointer*>(&reviewWindow));
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(body, 14);
        gtk_window_set_child(window, body);
        auto title = text("Review staged changes");
        gtk_widget_add_css_class(title, "title-2");
        auto top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_box_append(GTK_BOX(top), title);
        if (host.production && host.production()) gtk_box_append(GTK_BOX(top), pill("Production connection", "kind-key"));
        gtk_box_append(GTK_BOX(body), top);
        auto where = text(host.connection ? host.connection() : "");
        gtk_label_set_selectable(GTK_LABEL(where), true);
        gtk_widget_add_css_class(where, "mono");
        gtk_box_append(GTK_BOX(body), where);
        auto guidance = text("");
        gtk_box_append(GTK_BOX(body), guidance);
        auto count = text("");
        gtk_widget_add_css_class(count, "dim-label");
        gtk_box_append(GTK_BOX(body), count);
        auto columns = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
        gtk_widget_set_vexpand(columns, true);
        auto list = gtk_list_box_new();
        gtk_accessible_update_property(GTK_ACCESSIBLE(list), GTK_ACCESSIBLE_PROPERTY_LABEL, "Staged changes", -1);
        auto listScroll = scroller(list);
        gtk_widget_set_size_request(listScroll, 260, -1);
        gtk_paned_set_start_child(GTK_PANED(columns), listScroll);
        gtk_paned_set_shrink_start_child(GTK_PANED(columns), false);
        auto detail = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(detail, 6);
        auto heading = text("");
        gtk_widget_add_css_class(heading, "heading");
        auto values = text("");
        gtk_label_set_selectable(GTK_LABEL(values), true);
        auto original = gtk_expander_new("Original row");
        auto originalText = text("");
        gtk_label_set_selectable(GTK_LABEL(originalText), true);
        gtk_widget_add_css_class(originalText, "mono");
        gtk_expander_set_child(GTK_EXPANDER(original), originalText);
        auto statementCaption = capsLabel("Statements");
        auto statementText = text("");
        gtk_label_set_selectable(GTK_LABEL(statementText), true);
        gtk_widget_add_css_class(statementText, "mono");
        for (auto part : {heading, values, original, statementCaption, statementText}) gtk_box_append(GTK_BOX(detail), part);
        gtk_paned_set_end_child(GTK_PANED(columns), scroller(detail));
        gtk_box_append(GTK_BOX(body), columns);
        auto actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        auto remove = gtk_button_new_with_label("Remove selected change");
        gtk_box_append(GTK_BOX(actions), remove);
        gtk_box_append(GTK_BOX(body), actions);
        auto footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_halign(footer, GTK_ALIGN_END);
        button(footer, "Close", [window] { gtk_window_destroy(window); });
        button(footer, "Discard batch…", [this] { confirmDiscard(); });
        auto apply = button(footer, EngineChanges::applyLabel(pending.size()), [this, window] {
            gtk_window_destroy(window);
            applyPending();
        });
        gtk_widget_add_css_class(apply, "suggested-action");
        reviewApply = apply;
        g_object_add_weak_pointer(G_OBJECT(apply), reinterpret_cast<gpointer*>(&reviewApply));
        gtk_box_append(GTK_BOX(body), footer);

        struct Review {
            StagedRowEdits* self;
            GtkWidget *list, *heading, *values, *original, *originalText, *statementText, *remove, *apply, *guidance, *count;
            std::string engine, stepwise;
            std::function<std::string(const Table&, const Change&)> describe;
            void fill(int select) {
                while (auto child = gtk_widget_get_first_child(list)) gtk_list_box_remove(GTK_LIST_BOX(list), child);
                for (size_t i = 0; i < self->pending.size(); ++i) {
                    auto row = StagedRowEdits::text(self->pending[i].caption(i + 1), false);
                    gtk_label_set_ellipsize(GTK_LABEL(row), PANGO_ELLIPSIZE_END);
                    gtk_widget_set_margin_top(row, 4);
                    gtk_widget_set_margin_bottom(row, 4);
                    gtk_list_box_append(GTK_LIST_BOX(list), row);
                }
                const auto total = self->pending.size();
                gtk_label_set_text(GTK_LABEL(count), total == 0 ? "No staged changes remain" :
                    (std::to_string(total) + (total == 1 ? " staged change" : " staged changes")).c_str());
                const bool canApply = total > 0 && self->enabled();
                gtk_label_set_text(GTK_LABEL(guidance), total == 0 ? "" : canApply ?
                    (!stepwise.empty() ? stepwise : engine + " applies the remaining changes in one transaction. A conflict rolls back the batch.").c_str() :
                    "You can inspect or remove staged changes. Close this review and enable row edits to apply them.");
                gtk_button_set_label(GTK_BUTTON(apply), EngineChanges::applyLabel(total).c_str());
                gtk_widget_set_sensitive(apply, canApply);
                if (total > 0) gtk_list_box_select_row(GTK_LIST_BOX(list), gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), std::clamp(select, 0, static_cast<int>(total) - 1)));
                show();
            }
            void show() {
                const auto row = gtk_list_box_get_selected_row(GTK_LIST_BOX(list));
                const auto index = row ? gtk_list_box_row_get_index(row) : -1;
                gtk_widget_set_sensitive(remove, index >= 0);
                if (index < 0 || static_cast<size_t>(index) >= self->pending.size()) {
                    for (auto label : {heading, values, statementText}) gtk_label_set_text(GTK_LABEL(label), "");
                    gtk_widget_set_visible(original, false);
                    return;
                }
                const auto& change = self->pending[static_cast<size_t>(index)];
                gtk_label_set_text(GTK_LABEL(heading), (std::string(EngineChanges::kindName(change.kind)) + " · " + change.table).c_str());
                const auto known = self->staged.find(change.table);
                gtk_label_set_text(GTK_LABEL(values), (describe && known != self->staged.end() ? describe(known->second, change) : change.reviewValues()).c_str());
                gtk_expander_set_label(GTK_EXPANDER(original), change.kind == Kind::remove ? "Row to delete" : "Original row");
                gtk_expander_set_expanded(GTK_EXPANDER(original), change.kind == Kind::remove);
                gtk_label_set_text(GTK_LABEL(originalText), change.reviewOriginal().c_str());
                gtk_widget_set_visible(original, !change.original.empty());
                std::string problem, shown;
                for (const auto& statement : self->statementsFor(change, problem)) shown += (shown.empty() ? "" : "\n\n") + statement.text();
                gtk_label_set_text(GTK_LABEL(statementText), problem.empty() ? shown.c_str() : problem.c_str());
            }
        };
        auto state = new Review{this, list, heading, values, original, originalText, statementText, remove, apply, guidance, count,
            engine ? engine->name : std::string("The database"), engine ? engine->guidance : std::string(),
            engine ? engine->reviewValues : nullptr};
        g_object_set_data_full(G_OBJECT(window), "staged-review", state, +[](gpointer data) { delete static_cast<Review*>(data); });
        g_signal_connect(list, "row-selected", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow*, gpointer data) {
            static_cast<Review*>(data)->show();
        }), state);
        onClick(remove, [this, state] {
            const auto row = gtk_list_box_get_selected_row(GTK_LIST_BOX(state->list));
            if (!row) return;
            const auto index = gtk_list_box_row_get_index(row);
            if (index < 0 || static_cast<size_t>(index) >= pending.size()) return;
            pending.erase(pending.begin() + index);
            refresh();
            say(pending.empty() ? "Changes discarded" : "Change removed from the batch · nothing has been written yet");
            state->fill(index);
        });
        state->fill(0);
        gtk_window_present(window);
        return GTK_WIDGET(window);
    }

    void discard() {
        pending.clear();
        staged.clear();
        refresh();
        if (reviewWindow) gtk_window_destroy(GTK_WINDOW(reviewWindow));
        say("Changes discarded");
    }

    // Discard asks first.
    GtkWidget* confirmDiscard() {
        if (pending.empty() || !idle()) return nullptr;
        auto window = dialog("Discard staged changes?", 440, 150);
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(body, 16);
        gtk_window_set_child(window, body);
        gtk_box_append(GTK_BOX(body), text("Discard " + std::to_string(pending.size()) + " local changes? No database writes have been made."));
        auto actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_halign(actions, GTK_ALIGN_END);
        auto cancel = button(actions, "Cancel", [window] { gtk_window_destroy(window); });
        auto confirm = button(actions, "Discard", [this, window] {
            gtk_window_destroy(window);
            discard();
        });
        gtk_widget_add_css_class(confirm, "destructive-action");
        gtk_box_append(GTK_BOX(body), actions);
        gtk_window_set_focus(window, cancel);
        gtk_window_present(window);
        return GTK_WIDGET(window);
    }

    void applyPending() {
        if (pending.empty() || !enabled() || !idle()) return;
        const auto engine = host.engine();
        if (!engine) return;
        const auto batch = pending;
        auto weak = std::weak_ptr<bool>(alive);
        // A change-by-change engine may stop part way: what it wrote leaves the batch, the rest stays staged.
        auto partial = std::make_shared<std::optional<EngineChanges::PartialApply>>();
        host.work("Applying staged changes…", [batch, engine = *engine, partial](GCancellable* cancel) {
            try { engine.apply(batch, cancel); }
            catch (const EngineChanges::PartialApply& stop) { partial->emplace(stop); }
        }, [this, weak, partial, count = batch.size()] {
            if (!weak.lock()) return;
            if (*partial) {
                const auto written = std::min((*partial)->applied, pending.size());
                pending.erase(pending.begin(), pending.begin() + static_cast<std::ptrdiff_t>(written));
                if (pending.empty()) staged.clear();
                refresh();
                const std::string message = (*partial)->what();
                say(message);
                if (written > 0 && host.reload) host.reload(message);
                return;
            }
            pending.clear();
            staged.clear();
            refresh();
            const auto message = EngineChanges::committed(count);
            say(message);
            if (host.reload) host.reload(message);
        });
    }
};
