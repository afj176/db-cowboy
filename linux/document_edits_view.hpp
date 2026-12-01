#pragma once

// Staged document edits for the MongoDB and ArangoDB workspaces (README, MongoDB and ArangoDB): the "Enable document
// edits" toggle on a collection's documents, Insert / Edit / Delete, the document dialog (the whole document as JSON,
// or its top-level fields one by one), the review window with each change's field diff and exact operation, and the
// apply. The same flow and wording as row edits (engine_changes_view.hpp); the engine reads and writes through the
// functions in Engine (mongo_document_edits.hpp, arango_document_edits.hpp). Off, the workspace is as it was.

#include "document_edits.hpp"
#include "ui_helpers.hpp"

#include <gtk/gtk.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class StagedDocumentEdits {
public:
    using Change = DocumentEdits::Change;
    using Kind = DocumentEdits::Kind;
    using Collection = DocumentEdits::Collection;

    // The engine, bound to the workspace's current session. inspect, snapshot, nonAtomic and apply run on a worker
    // thread; newDocument, check and plan on the main thread.
    struct Engine {
        std::string name;  // "MongoDB" or "ArangoDB"
        std::function<Collection(const std::string&, GCancellable*)> inspect;
        std::function<Change(const Collection&, Kind, const std::string&, GCancellable*)> snapshot;
        std::function<std::string(const Collection&)> newDocument;
        std::function<Change(const Collection&, const std::optional<Change>&, const std::string&)> check;
        std::function<std::vector<std::string>(const Change&)> plan;
        std::function<std::optional<std::string>(GCancellable*)> nonAtomic;
        std::function<void(const std::vector<Change>&, GCancellable*)> apply;
    };

    struct Host {
        GtkWindow* window{};
        // The view's one background operation: work(caption, on a worker, then on the main thread). An exception from
        // the worker becomes the view's message and the main-thread part doesn't run.
        std::function<void(const char*, std::function<void(GCancellable*)>, std::function<void()>)> work;
        std::function<bool()> idle;
        std::function<void(const std::string&)> say;
        std::function<std::optional<Engine>()> engine;
        std::function<std::string()> connection;  // "MongoDB · host:port/database"
        std::function<bool()> production;
        // The collection whose documents are browsed (not a query, a graph or another mode), and the selected document's key.
        std::function<std::optional<std::string>()> collection;
        std::function<std::optional<std::string>()> selectedKey;
        // Reads the collection's current page again, then says the message.
        std::function<void(const std::string&)> reload;
    };

private:
    Host host;
    GtkWidget *bar{}, *toggle{}, *insertButton{}, *editButton{}, *deleteButton{}, *reviewButton{}, *discardButton{}, *summary{}, *reason{};
    std::optional<Collection> info;
    bool inspecting = false, quiet = false;
    std::vector<Change> pending;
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

    static std::string bufferText(GtkWidget* view) {
        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
        GtkTextIter start, end;
        gtk_text_buffer_get_bounds(buffer, &start, &end);
        std::unique_ptr<char, decltype(&g_free)> typed(gtk_text_buffer_get_text(buffer, &start, &end, false), g_free);
        return typed.get();
    }

    static GtkWidget* editor(const std::string& value, int height) {
        auto view = gtk_text_view_new();
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), true);
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)), value.c_str(), -1);
        auto scroll = gtk_scrolled_window_new();
        gtk_widget_set_hexpand(scroll, true);
        gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), height);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), view);
        g_object_set_data(G_OBJECT(scroll), "editor", view);
        return scroll;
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
    std::optional<std::string> shownCollection() const { return host.collection ? host.collection() : std::nullopt; }

    void inspect() {
        const auto name = shownCollection();
        if (!name || !enabled() || info || inspecting) return;
        const auto engine = host.engine ? host.engine() : std::nullopt;
        if (!engine) return;
        inspecting = true;
        refresh();
        auto result = std::make_shared<Collection>();
        auto weak = std::weak_ptr<bool>(alive);
        host.work("Checking what can be edited…", [result, engine = *engine, name = *name](GCancellable* cancel) {
            // A collection that can't be read can't be edited: the reason is the error.
            try { *result = engine.inspect(name, cancel); }
            catch (const std::exception& error) {
                if (cancel && g_cancellable_is_cancelled(cancel)) throw;
                *result = Collection{name, std::string("This collection can't be edited: ") + error.what()};
            }
        }, [this, weak, result, name = *name] {
            if (!weak.lock()) return;
            inspecting = false;
            if (shownCollection() == name && enabled()) info = std::move(*result);
            refresh();
            if (info) say(info->editable() ? "Document edits on for " + name + " · nothing is written until you review and apply" : info->readOnly);
        });
        // A refused operation (another one running) never calls back.
        if (idle()) { inspecting = false; refresh(); }
    }

public:
    explicit StagedDocumentEdits(Host host) : host(std::move(host)) {}
    StagedDocumentEdits(const StagedDocumentEdits&) = delete;
    StagedDocumentEdits& operator=(const StagedDocumentEdits&) = delete;
    ~StagedDocumentEdits() { *alive = false; }

    // The most recent review window and document dialog, for the checks.
    GtkWidget *reviewWindow{}, *documentWindow{};

    bool enabled() const { return toggle && gtk_check_button_get_active(GTK_CHECK_BUTTON(toggle)); }
    const std::vector<Change>& batch() const { return pending; }
    const std::optional<Collection>& inspected() const { return info; }
    GtkWidget* toggleButton() const { return toggle; }
    GtkWidget* insertAction() const { return insertButton; }

    // The --startup-check: on an open collection the toggle starts off with no actions shown; turned on it checks the
    // collection and offers the actions; turned off it hides them again. Nothing is staged or applied. wait() waits
    // for the view's operation; message() is the view's latest message.
    bool verifyToggle(const auto& wait, const std::string& name, const std::function<std::string()>& message) {
        if (shownCollection() != name || enabled() || gtk_widget_get_visible(insertButton) || !gtk_widget_get_sensitive(toggle) ||
            !gtk_widget_get_visible(bar) || !pending.empty()) return false;
        gtk_check_button_set_active(GTK_CHECK_BUTTON(toggle), true);
        const bool on = wait() && info && info->editable() && gtk_widget_get_visible(insertButton) && gtk_widget_get_sensitive(insertButton) &&
            message().starts_with("Document edits on for " + name);
        gtk_check_button_set_active(GTK_CHECK_BUTTON(toggle), false);
        return on && !info && !gtk_widget_get_visible(insertButton) && pending.empty();
    }

    GtkWidget* widget() {
        bar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_widget_add_css_class(bar, "staged-changes");
        auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        toggle = gtk_check_button_new_with_label("Enable document edits");
        gtk_widget_set_tooltip_text(toggle, "Stage inserts, edits and deletes. Review and apply the batch to write them.");
        gtk_box_append(GTK_BOX(row), toggle);
        insertButton = button(row, "Insert document", [this] { stageInsert(); });
        editButton = button(row, "Edit selected document", [this] { stageEdit(); });
        deleteButton = button(row, "Delete selected document", [this] { stageDelete(); });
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
        g_signal_connect_swapped(toggle, "toggled", G_CALLBACK(+[](StagedDocumentEdits* self) {
            if (!self->enabled()) {
                self->info.reset();
                self->inspecting = false;
            }
            if (self->quiet) return;
            self->refresh();
            self->inspect();
        }), this);
        refresh();
        return bar;
    }

    // Turns document edits off: when a collection opens, the mode changes, or the connection changes. The staged
    // batch stays (a connection change is refused while it holds changes; see blocksSwitch).
    void reset() {
        if (!toggle) return;
        quiet = true;
        gtk_check_button_set_active(GTK_CHECK_BUTTON(toggle), false);
        quiet = false;
        info.reset();
        inspecting = false;
        refresh();
    }

    // Says that staged changes must be applied or discarded first, and returns true, before a switch or disconnect.
    bool blocksSwitch() const {
        if (pending.empty()) return false;
        say("Apply or discard staged changes before switching or reconnecting.");
        return true;
    }

    void refresh() {
        if (!bar) return;
        const bool on = enabled(), connected = host.engine && host.engine().has_value(), free = idle() && !inspecting;
        const auto shown = shownCollection();
        if (info && info->name != shown) info.reset();
        gtk_widget_set_visible(bar, connected || !pending.empty());
        gtk_widget_set_sensitive(toggle, connected && idle() && !inspecting);
        for (auto action : {insertButton, editButton, deleteButton}) gtk_widget_set_visible(action, on);
        const bool ready = on && free && info && info->editable();
        const bool picked = host.selectedKey && host.selectedKey().has_value();
        gtk_widget_set_sensitive(insertButton, ready);
        gtk_widget_set_sensitive(editButton, ready && picked);
        gtk_widget_set_sensitive(deleteButton, ready && picked);
        const auto why = info && !info->editable() ? info->readOnly : std::string();
        gtk_widget_set_tooltip_text(insertButton, (why.empty() ? "Stage a new document. Nothing is written until you review and apply." : why).c_str());
        gtk_widget_set_tooltip_text(editButton, (!why.empty() ? why : picked ? "Stage changes to the selected document" : "Select a document to edit it").c_str());
        gtk_widget_set_tooltip_text(deleteButton, (!why.empty() ? why : picked ? "Stage deletion of the selected document" : "Select a document to delete it").c_str());
        std::string note;
        if (on && connected) {
            if (!shown) note = "Open a collection's documents to stage changes. Queries stay read-only.";
            else if (inspecting || !info) note = "Checking what can be edited…";
            else if (!info->editable()) note = info->readOnly;
        }
        gtk_label_set_text(GTK_LABEL(reason), note.c_str());
        gtk_widget_set_visible(reason, !note.empty());
        gtk_label_set_text(GTK_LABEL(summary), DocumentEdits::summary(pending).c_str());
        gtk_widget_set_visible(summary, !pending.empty());
        gtk_widget_set_visible(reviewButton, !pending.empty());
        gtk_widget_set_visible(discardButton, !pending.empty());
        gtk_widget_set_sensitive(reviewButton, free && !pending.empty());
        gtk_widget_set_sensitive(discardButton, free && !pending.empty());
        gtk_button_set_label(GTK_BUTTON(reviewButton), on ? "Review and apply" : "Review changes");
    }

    // ---- Staging

    void staged() { refresh(); say("Changes staged locally · review and apply to commit"); }

    void snapshotThen(Kind kind, std::function<void(Change)> then) {
        const auto key = host.selectedKey ? host.selectedKey() : std::nullopt;
        const auto engine = host.engine();
        if (!key || !engine || !info) return;
        auto change = std::make_shared<Change>();
        auto weak = std::weak_ptr<bool>(alive);
        host.work("Reading the document…", [change, engine = *engine, collection = *info, kind, key = *key](GCancellable* cancel) {
            *change = engine.snapshot(collection, kind, key, cancel);
        }, [weak, change, then = std::move(then)] {
            if (!weak.lock()) return;
            then(std::move(*change));
        });
    }

    void stageInsert() {
        if (!enabled() || !info || !info->editable() || !idle()) return;
        const auto engine = host.engine();
        if (!engine) return;
        showDocumentDialog(*info, std::nullopt, engine->newDocument(*info));
    }

    void stageEdit() {
        if (!enabled() || !info || !info->editable() || !idle()) return;
        snapshotThen(Kind::edit, [this](Change snapshot) {
            if (DocumentEdits::alreadyStaged(pending, snapshot.identity())) {
                say("This document already has a pending edit or deletion. Apply or discard that batch first.");
                return;
            }
            const auto shown = DocumentEdits::indented(*snapshot.originalShown);
            showDocumentDialog(snapshot.collection, std::move(snapshot), shown);
        });
    }

    void stageDelete() {
        if (!enabled() || !info || !info->editable() || !idle()) return;
        snapshotThen(Kind::remove, [this](Change snapshot) {
            const auto label = snapshot.label;
            if (const auto refused = DocumentEdits::add(pending, std::move(snapshot))) { say(*refused); return; }
            refresh();
            say("Deletion of " + label + " staged · nothing has been written yet");
        });
    }

    // The document editor: the whole document as JSON, or its top-level fields one by one. A document the engine
    // refuses keeps the dialog open with the reason.
    GtkWidget* showDocumentDialog(const Collection& collection, std::optional<Change> original, const std::string& document) {
        const auto engine = host.engine();
        if (!engine) return nullptr;
        if (documentWindow) gtk_window_destroy(GTK_WINDOW(documentWindow));
        const bool insert = !original;
        const auto heading = insert ? "Insert into " + collection.name : "Edit document / " + collection.name + " / " + original->label;
        auto window = dialog(heading, 720, 620);
        documentWindow = GTK_WIDGET(window);
        g_object_add_weak_pointer(G_OBJECT(window), reinterpret_cast<gpointer*>(&documentWindow));
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(body, 14);
        gtk_window_set_child(window, body);
        auto title = text(heading);
        gtk_widget_add_css_class(title, "title-2");
        gtk_box_append(GTK_BOX(body), title);
        const auto format = engine->name == "MongoDB"
            ? std::string("Write the document as relaxed Extended JSON: ObjectIds as {\"$oid\": …}, dates as {\"$date\": …}, decimals as {\"$numberDecimal\": …}. Fields you leave as they were keep their BSON types.")
            : collection.edge ? std::string("Write the edge as JSON. _from and _to are document _ids, collection/key.") : std::string("Write the document as JSON.");
        auto note = text("This stages the change locally. Nothing is written until you review and apply. " + format);
        gtk_widget_add_css_class(note, "dim-label");
        gtk_box_append(GTK_BOX(body), note);
        if (!insert) {
            auto fixed = text(std::string(engine->name == "MongoDB" ? "_id" : "_key and _id") + " can't change; to move a document, insert a copy and delete it.");
            gtk_widget_add_css_class(fixed, "dim-label");
            gtk_box_append(GTK_BOX(body), fixed);
        }
        auto forms = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        auto asJson = gtk_check_button_new_with_label("JSON document");
        auto asFields = gtk_check_button_new_with_label("Fields");
        gtk_check_button_set_group(GTK_CHECK_BUTTON(asFields), GTK_CHECK_BUTTON(asJson));
        gtk_check_button_set_active(GTK_CHECK_BUTTON(asJson), true);
        gtk_box_append(GTK_BOX(forms), asJson);
        gtk_box_append(GTK_BOX(forms), asFields);
        gtk_box_append(GTK_BOX(body), forms);
        auto json = editor(document, 340);
        gtk_widget_set_vexpand(json, true);
        auto jsonView = GTK_WIDGET(g_object_get_data(G_OBJECT(json), "editor"));
        gtk_accessible_update_property(GTK_ACCESSIBLE(jsonView), GTK_ACCESSIBLE_PROPERTY_LABEL, "Document JSON", -1);
        gtk_box_append(GTK_BOX(body), json);
        auto fieldsBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        auto fieldsPanel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        auto fieldsScroll = scroller(fieldsBox);
        gtk_widget_set_vexpand(fieldsScroll, true);
        gtk_box_append(GTK_BOX(fieldsPanel), fieldsScroll);
        auto addRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_box_append(GTK_BOX(fieldsPanel), addRow);
        gtk_widget_set_visible(fieldsPanel, false);
        gtk_widget_set_vexpand(fieldsPanel, true);
        gtk_box_append(GTK_BOX(body), fieldsPanel);
        auto problem = text("");
        gtk_widget_add_css_class(problem, "error");
        gtk_widget_set_visible(problem, false);
        gtk_box_append(GTK_BOX(body), problem);

        struct Row { GtkWidget *name, *value, *remove; };
        struct Form {
            GtkWidget *json, *jsonView, *fieldsBox, *fieldsPanel, *problem, *asJson, *asFields;
            std::vector<Row> rows;
            bool switching = false;
            void show(const std::string& message) {
                gtk_label_set_text(GTK_LABEL(problem), message.c_str());
                gtk_widget_set_visible(problem, !message.empty());
            }
            void add(const std::string& name, const std::string& value, bool existing) {
                auto line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
                auto nameEntry = gtk_entry_new();
                gtk_editable_set_text(GTK_EDITABLE(nameEntry), name.c_str());
                gtk_entry_set_placeholder_text(GTK_ENTRY(nameEntry), "field");
                gtk_editable_set_editable(GTK_EDITABLE(nameEntry), !existing);
                gtk_widget_add_css_class(nameEntry, "mono");
                gtk_widget_set_size_request(nameEntry, 170, -1);
                gtk_accessible_update_property(GTK_ACCESSIBLE(nameEntry), GTK_ACCESSIBLE_PROPERTY_LABEL, "Field name", -1);
                auto valueScroll = editor(value, 34);
                auto valueView = GTK_WIDGET(g_object_get_data(G_OBJECT(valueScroll), "editor"));
                gtk_accessible_update_property(GTK_ACCESSIBLE(valueView), GTK_ACCESSIBLE_PROPERTY_LABEL,
                    ((name.empty() ? std::string("New field") : name) + " · JSON value").c_str(), -1);
                auto remove = gtk_check_button_new_with_label("Remove");
                gtk_box_append(GTK_BOX(line), nameEntry);
                gtk_box_append(GTK_BOX(line), valueScroll);
                gtk_box_append(GTK_BOX(line), remove);
                gtk_box_append(GTK_BOX(fieldsBox), line);
                rows.push_back({nameEntry, valueView, remove});
            }
            std::string composed() const {
                std::vector<std::pair<std::string, std::string>> members;
                for (const auto& row : rows) {
                    if (gtk_check_button_get_active(GTK_CHECK_BUTTON(row.remove))) continue;
                    std::string name = gtk_editable_get_text(GTK_EDITABLE(row.name));
                    auto value = bufferText(row.value);
                    if (name.empty() && value.find_first_not_of(" \t\r\n") == std::string::npos) continue;
                    members.emplace_back(std::move(name), std::move(value));
                }
                return DocumentEdits::compose(members);
            }
            bool fieldsShown() const { return gtk_check_button_get_active(GTK_CHECK_BUTTON(asFields)); }
            void toFields() {
                try {
                    const auto parsed = DocumentEdits::fields(bufferText(jsonView));
                    rows.clear();
                    while (auto child = gtk_widget_get_first_child(fieldsBox)) gtk_box_remove(GTK_BOX(fieldsBox), child);
                    for (const auto& [name, value] : parsed) add(name, value, true);
                    gtk_widget_set_visible(json, false);
                    gtk_widget_set_visible(fieldsPanel, true);
                    show("");
                } catch (const std::exception& error) {
                    show(std::string("Fix the JSON before editing field by field: ") + error.what());
                    switching = true;
                    gtk_check_button_set_active(GTK_CHECK_BUTTON(asJson), true);
                    switching = false;
                }
            }
            void toJson() {
                try {
                    const auto text = DocumentEdits::indented(composed());
                    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(jsonView)), text.c_str(), -1);
                    gtk_widget_set_visible(fieldsPanel, false);
                    gtk_widget_set_visible(json, true);
                    show("");
                } catch (const std::exception& error) {
                    show(error.what());
                    switching = true;
                    gtk_check_button_set_active(GTK_CHECK_BUTTON(asFields), true);
                    switching = false;
                }
            }
        };
        auto form = new Form{json, jsonView, fieldsBox, fieldsPanel, problem, asJson, asFields};
        g_object_set_data_full(G_OBJECT(window), "document-form", form, +[](gpointer data) { delete static_cast<Form*>(data); });
        button(addRow, "Add field", [form] { form->add("", "", false); });
        g_signal_connect(asFields, "toggled", G_CALLBACK(+[](GtkCheckButton* check, gpointer data) {
            auto form = static_cast<Form*>(data);
            if (form->switching || !gtk_check_button_get_active(check)) return;
            form->toFields();
        }), form);
        g_signal_connect(asJson, "toggled", G_CALLBACK(+[](GtkCheckButton* check, gpointer data) {
            auto form = static_cast<Form*>(data);
            if (form->switching || !gtk_check_button_get_active(check)) return;
            form->toJson();
        }), form);

        auto footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_halign(footer, GTK_ALIGN_END);
        button(footer, "Cancel", [window] { gtk_window_destroy(window); });
        auto stage = button(footer, insert ? "Stage insert" : "Stage changes", [this, window, form, collection, original, engine = *engine] {
            Change change;
            try {
                const auto written = form->fieldsShown() ? form->composed() : bufferText(form->jsonView);
                change = engine.check(collection, original, written);
            } catch (const std::exception& error) {
                form->show(error.what());
                return;
            }
            if (const auto refused = DocumentEdits::add(pending, std::move(change))) { form->show(*refused); return; }
            gtk_window_destroy(window);
            staged();
        });
        gtk_widget_add_css_class(stage, "suggested-action");
        g_object_set_data(G_OBJECT(window), "stage", stage);
        gtk_box_append(GTK_BOX(body), footer);
        gtk_window_present(window);
        return GTK_WIDGET(window);
    }

    // ---- Review, discard and apply

    void review() {
        if (pending.empty() || !idle()) return;
        const auto engine = host.engine();
        if (!engine) return;
        auto reason = std::make_shared<std::optional<std::string>>();
        auto weak = std::weak_ptr<bool>(alive);
        host.work("Checking how the batch will apply…", [reason, engine = *engine](GCancellable* cancel) {
            *reason = engine.nonAtomic(cancel);
        }, [this, weak, reason] {
            if (!weak.lock()) return;
            showReview(*reason);
        });
    }

    GtkWidget* showReview(const std::optional<std::string>& oneByOne) {
        if (pending.empty()) return nullptr;
        if (reviewWindow) gtk_window_destroy(GTK_WINDOW(reviewWindow));
        const auto engine = host.engine ? host.engine() : std::nullopt;
        if (!engine) return nullptr;
        auto window = dialog("Review staged changes", 920, 620);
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
        if (oneByOne) {
            auto warning = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
            gtk_box_append(GTK_BOX(warning), pill("Not atomic", "kind-key"));
            gtk_box_append(GTK_BOX(warning), text(*oneByOne + " The changes are applied one by one, in order; the first conflict or error stops the batch, and the changes before it stay written."));
            gtk_box_append(GTK_BOX(body), warning);
        }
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
        gtk_widget_set_size_request(listScroll, 280, -1);
        gtk_paned_set_start_child(GTK_PANED(columns), listScroll);
        gtk_paned_set_shrink_start_child(GTK_PANED(columns), false);
        auto detail = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(detail, 6);
        auto heading = text("");
        gtk_widget_add_css_class(heading, "heading");
        auto diffCaption = capsLabel("Changes");
        auto diff = text("");
        gtk_label_set_selectable(GTK_LABEL(diff), true);
        gtk_widget_add_css_class(diff, "mono");
        gtk_accessible_update_property(GTK_ACCESSIBLE(diff), GTK_ACCESSIBLE_PROPERTY_LABEL, "Field changes: added, removed and changed paths", -1);
        auto original = gtk_expander_new("Original document");
        auto originalText = text("");
        gtk_label_set_selectable(GTK_LABEL(originalText), true);
        gtk_widget_add_css_class(originalText, "mono");
        gtk_expander_set_child(GTK_EXPANDER(original), originalText);
        auto operationCaption = capsLabel("Operation");
        auto operation = text("");
        gtk_label_set_selectable(GTK_LABEL(operation), true);
        gtk_widget_add_css_class(operation, "mono");
        gtk_accessible_update_property(GTK_ACCESSIBLE(operation), GTK_ACCESSIBLE_PROPERTY_LABEL, "Operation that will run, with its values", -1);
        for (auto part : {heading, diffCaption, diff, original, operationCaption, operation}) gtk_box_append(GTK_BOX(detail), part);
        gtk_paned_set_end_child(GTK_PANED(columns), scroller(detail));
        gtk_box_append(GTK_BOX(body), columns);
        auto actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        auto remove = gtk_button_new_with_label("Remove selected change");
        gtk_box_append(GTK_BOX(actions), remove);
        gtk_box_append(GTK_BOX(body), actions);
        auto footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_halign(footer, GTK_ALIGN_END);
        button(footer, "Close", [window] { gtk_window_destroy(window); });
        auto apply = button(footer, "", [this, window] {
            gtk_window_destroy(window);
            applyPending();
        });
        gtk_widget_add_css_class(apply, "suggested-action");
        gtk_box_append(GTK_BOX(body), footer);

        struct Review {
            StagedDocumentEdits* self;
            GtkWidget *list, *heading, *diff, *original, *originalText, *operation, *remove, *apply, *guidance, *count, *diffCaption, *operationCaption;
            Engine engine;
            bool oneByOne;
            void fill(int select) {
                while (auto child = gtk_widget_get_first_child(list)) gtk_list_box_remove(GTK_LIST_BOX(list), child);
                for (size_t i = 0; i < self->pending.size(); ++i) {
                    auto row = StagedDocumentEdits::text(self->pending[i].caption(i + 1), false);
                    gtk_label_set_ellipsize(GTK_LABEL(row), PANGO_ELLIPSIZE_END);
                    gtk_widget_set_margin_top(row, 4);
                    gtk_widget_set_margin_bottom(row, 4);
                    gtk_list_box_append(GTK_LIST_BOX(list), row);
                }
                const auto total = self->pending.size();
                gtk_label_set_text(GTK_LABEL(count), total == 0 ? "No staged changes remain" :
                    (DocumentEdits::count(total) + (total == 1 ? " staged change" : " staged changes")).c_str());
                const bool canApply = total > 0 && self->enabled();
                gtk_label_set_text(GTK_LABEL(guidance), total == 0 ? "" : !canApply ?
                    "You can inspect or remove staged changes. Close this review and enable document edits to apply them." :
                    !oneByOne ? (engine.name + " applies the remaining changes in one transaction. A conflict rolls back the batch.").c_str() :
                    "A document that changed since it was staged is a conflict and stops the batch there.");
                gtk_button_set_label(GTK_BUTTON(apply), ("Apply " + DocumentEdits::count(total) + (total == 1 ? " change" : " changes")).c_str());
                gtk_widget_set_visible(apply, canApply);
                gtk_widget_set_sensitive(apply, canApply);
                if (total > 0) gtk_list_box_select_row(GTK_LIST_BOX(list), gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), std::clamp(select, 0, static_cast<int>(total) - 1)));
                show();
            }
            void show() {
                const auto row = gtk_list_box_get_selected_row(GTK_LIST_BOX(list));
                const auto index = row ? gtk_list_box_row_get_index(row) : -1;
                gtk_widget_set_sensitive(remove, index >= 0);
                const bool chosen = index >= 0 && static_cast<size_t>(index) < self->pending.size();
                for (auto part : {diffCaption, operationCaption}) gtk_widget_set_visible(part, chosen);
                if (!chosen) {
                    for (auto label : {heading, diff, operation}) gtk_label_set_text(GTK_LABEL(label), "");
                    gtk_widget_set_visible(original, false);
                    return;
                }
                const auto& change = self->pending[static_cast<size_t>(index)];
                gtk_label_set_text(GTK_LABEL(heading), change.title().c_str());
                try { gtk_label_set_text(GTK_LABEL(diff), change.reviewDiff(engine.name).c_str()); }
                catch (const std::exception& error) { gtk_label_set_text(GTK_LABEL(diff), error.what()); }
                gtk_expander_set_label(GTK_EXPANDER(original), change.kind == Kind::remove ? "Document to delete" : "Original document");
                gtk_expander_set_expanded(GTK_EXPANDER(original), false);
                std::string shown;
                if (change.originalShown) { try { shown = DocumentEdits::indented(*change.originalShown); } catch (const std::exception&) { shown = *change.originalShown; } }
                gtk_label_set_text(GTK_LABEL(originalText), shown.c_str());
                gtk_widget_set_visible(original, change.originalShown.has_value());
                std::string planned;
                try { for (const auto& step : engine.plan(change)) planned += (planned.empty() ? "" : "\n\n") + step; }
                catch (const std::exception& error) { planned = error.what(); }
                gtk_label_set_text(GTK_LABEL(operation), planned.c_str());
            }
        };
        auto state = new Review{this, list, heading, diff, original, originalText, operation, remove, apply, guidance, count, diffCaption,
            operationCaption, *engine, oneByOne.has_value()};
        g_object_set_data_full(G_OBJECT(window), "document-review", state, +[](gpointer data) { delete static_cast<Review*>(data); });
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
            state->fill(index);
        });
        state->fill(0);
        gtk_window_present(window);
        return GTK_WIDGET(window);
    }

    void discard() {
        pending.clear();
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
        gtk_box_append(GTK_BOX(body), text("Discard " + DocumentEdits::count(pending.size()) + " local changes? No database writes have been made."));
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
        struct Outcome { bool applied = false; std::string failure; size_t written = 0; };
        auto outcome = std::make_shared<Outcome>();
        const auto batch = pending;
        auto weak = std::weak_ptr<bool>(alive);
        host.work(("Applying " + DocumentEdits::count(batch.size()) + (batch.size() == 1 ? " change…" : " changes…")).c_str(),
            [batch, outcome, engine = *engine](GCancellable* cancel) {
            try { engine.apply(batch, cancel); outcome->applied = true; }
            catch (const DocumentEdits::ApplyError& error) { outcome->failure = error.what(); outcome->written = error.written; }
            catch (const std::exception& error) { outcome->failure = error.what(); }
        }, [this, weak, outcome, count = batch.size()] {
            if (!weak.lock()) return;
            if (outcome->applied) {
                pending.clear();
                refresh();
                const auto message = "Committed " + DocumentEdits::count(count) + (count == 1 ? " change" : " changes");
                say(message);
                if (host.reload) host.reload(message);
                return;
            }
            const auto failure = outcome->failure.empty() ? std::string("The batch was not applied.") : outcome->failure;
            pending.erase(pending.begin(), pending.begin() + static_cast<std::ptrdiff_t>(std::min(outcome->written, pending.size())));
            refresh();
            const auto kept = pending.empty() ? std::string() : std::string(" The ") + (outcome->written > 0 ? "unapplied" : "staged") + " changes are kept.";
            say(failure + kept);
            if (outcome->written > 0 && host.reload) host.reload(failure + kept);
        });
    }
};
