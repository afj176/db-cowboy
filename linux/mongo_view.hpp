#pragma once

#include "engine_page.hpp"
#include "workspace_shortcut.hpp"

#include "mongo_workspace.hpp"
#include "mongo_schema.hpp"
#include "mongo_extras_view.hpp"
#include "mongo_document_edits.hpp"
#include "document_edits_view.hpp"
#include "insight_window.hpp"
#include "search_window.hpp"
#include "server_window.hpp"
#include "rowdy_art.hpp"

#include <gtk/gtk.h>

#include <functional>

class MongoView : public EnginePage {
    struct Operation {
        std::function<void(GCancellable*)> work;
        std::function<void()> complete;
        std::string error;
    };
    struct AggregationRead {
        std::string pipeline;
        guint scope;
        unsigned stage;

        bool operator==(const AggregationRead&) const = default;
        std::string title() const {
            return stage == 0 ? "Full pipeline" : "Stage " + std::to_string(stage) + (scope == 2 ? " output" : " input");
        }
    };
    GtkWindow* window;
    GApplication* app;
    GtkWidget *endpoint{}, *database{}, *state{}, *notice{}, *collections{}, *documents{}, *details{};
    GtkWidget *connect{}, *disconnect{}, *refresh{}, *execute{}, *copy{}, *cancel{}, *mode{}, *query{}, *queryLabel{};
    GtkWidget *queryEditor{}, *resultHeading{};
    GtkWidget *objectSearch{}, *catalogEmpty{}, *catalogEmptyCard{};
    GtkWidget *documentTitle{}, *documentFacts{};
    std::string objectFilter;
    std::string filterDraft = "{}", pipelineDraft = "[]";
    guint queryMode = 0;
    GtkWidget *stageControls{}, *scope{}, *stageNumber{}, *stageField{};
    GtkWidget *orderControls{}, *documentOrder{};
    GtkWidget *pager{}, *previousPage{}, *nextPage{}, *pageLabel{};
    std::vector<int32_t> pageStarts;
    std::string appliedFilter;
    std::optional<MongoWorkspace::DocumentOrder> appliedOrder;
    std::optional<AggregationRead> appliedAggregation;
    std::shared_ptr<MongoWorkspace> session;
    // The address and database of the open session, for the Server window's own client (libmongoc clients are not
    // shared between threads). The password stays in memory only, as it does in the session.
    std::string sessionAddress, sessionDatabase;
    std::vector<MongoWorkspace::Source> sources;
    MongoWorkspace::Preview preview;
    std::unique_ptr<GCancellable, decltype(&g_object_unref)> operation{nullptr, g_object_unref};
    bool repopulating = false;
    // Reviewed document edits (README, MongoDB): staged on the browsed documents of a collection.
    std::unique_ptr<StagedDocumentEdits> edits;
    std::shared_ptr<MongoDocumentEdits> documentEditor;
    static constexpr const char* operationChoices[] = {"Documents", "Aggregation", "Indexes", "Validation", nullptr};

    static void clear(GtkWidget* box) {
        while (auto child = gtk_widget_get_first_child(box)) gtk_box_remove(GTK_BOX(box), child);
    }

    static GtkWidget* label(const std::string& text) {
        auto widget = gtk_label_new(text.c_str());
        gtk_label_set_xalign(GTK_LABEL(widget), 0);
        return widget;
    }

    static GtkWidget* scroll(GtkWidget* view, int height) {
        auto widget = gtk_scrolled_window_new();
        gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(widget), height);
        gtk_widget_set_vexpand(widget, true);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(widget), view);
        return widget;
    }

    static int index(GtkWidget* list) {
        auto row = gtk_list_box_get_selected_row(GTK_LIST_BOX(list));
        return row ? gtk_list_box_row_get_index(row) : -1;
    }

    static bool isView(GtkListBoxRow* row) {
        return g_object_get_data(G_OBJECT(gtk_list_box_row_get_child(row)), "mongo-is-view") != nullptr;
    }

    static GtkWidget* button(GtkWidget* row, const char* title, GCallback action, MongoView* view) {
        auto widget = gtk_button_new_with_label(title);
        gtk_box_append(GTK_BOX(row), widget);
        g_signal_connect_swapped(widget, "clicked", action, view);
        return widget;
    }

    MongoWorkspace::DocumentOrder selectedOrder() const {
        using Order = MongoWorkspace::DocumentOrder;
        const auto direction = gtk_drop_down_get_selected(GTK_DROP_DOWN(documentOrder));
        return direction == 1 ? Order::ascending : direction == 2 ? Order::descending : Order::server;
    }

    AggregationRead currentAggregation() const {
        const auto selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(scope));
        return {queryText(), selected, selected == 1 || selected == 2 ?
            static_cast<unsigned>(gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(stageNumber))) : 0U};
    }

    void controls() const {
        for (auto widget : {endpoint, database, connect, collections, documents, mode, query, stageControls, documentOrder})
            gtk_widget_set_sensitive(widget, !operation);
        gtk_button_set_label(GTK_BUTTON(connect), session ? "Switch connection" : "Connect");
        gtk_widget_set_sensitive(connect, !operation && *gtk_editable_get_text(GTK_EDITABLE(endpoint)));
        gtk_widget_set_sensitive(disconnect, !operation && session);
        gtk_widget_set_sensitive(refresh, !operation && session);
        gtk_widget_set_sensitive(objectSearch, !operation && session);
        const auto selected = index(collections);
        gtk_widget_set_sensitive(execute, !operation && session && selected >= 0 &&
            (!sources.at(selected).view || queryMode < 2));
        gtk_widget_set_sensitive(copy, !operation && index(documents) >= 0);
        const bool paging = !pageStarts.empty() && queryMode == 0 && selected >= 0 && !sources.at(selected).view;
        const bool currentFind = appliedOrder == selectedOrder() && appliedFilter == queryText();
        if (queryMode == 0)
            gtk_label_set_text(GTK_LABEL(resultHeading), appliedOrder && !currentFind ? "Documents · Previous read" : "Documents");
        if (queryMode == 1) {
            auto title = std::string("Aggregation");
            if (appliedAggregation) {
                title += " · " + appliedAggregation->title();
                if (*appliedAggregation != currentAggregation()) title += " · Previous read";
            }
            gtk_label_set_text(GTK_LABEL(resultHeading), title.c_str());
        }
        gtk_widget_set_visible(pager, paging);
        gtk_label_set_text(GTK_LABEL(pageLabel), (paging ? "Page " + std::to_string(pageStarts.size()) : "").c_str());
        gtk_widget_set_sensitive(previousPage, !operation && paging && currentFind && pageStarts.size() > 1);
        gtk_widget_set_sensitive(nextPage, !operation && paging && currentFind && preview.limited && !preview.documents.empty() &&
            pageStarts.back() <= G_MAXINT32 - static_cast<int32_t>(preview.documents.size()));
        gtk_widget_set_visible(cancel, operation != nullptr);
        gtk_widget_set_sensitive(cancel, operation && !g_cancellable_is_cancelled(operation.get()));
        if (edits) edits->refresh();
    }

    // The engine for staged document edits, bound to the session open now.
    std::optional<StagedDocumentEdits::Engine> editEngine() const {
        if (!session || !documentEditor) return std::nullopt;
        StagedDocumentEdits::Engine engine;
        const auto editor = documentEditor;
        engine.name = "MongoDB";
        engine.inspect = [editor](const std::string& name, GCancellable* cancel) { return editor->inspect(name, cancel); };
        engine.snapshot = [editor](const DocumentEdits::Collection& collection, DocumentEdits::Kind kind, const std::string& key, GCancellable* cancel) {
            return editor->snapshot(collection, kind, key, cancel);
        };
        engine.newDocument = [](const DocumentEdits::Collection& collection) { return MongoDocumentEdits::newDocument(collection); };
        engine.check = [editor](const DocumentEdits::Collection& collection, const std::optional<DocumentEdits::Change>& original, const std::string& text) {
            return editor->check(collection, original, text);
        };
        engine.plan = [editor](const DocumentEdits::Change& change) { return editor->plan(change); };
        engine.nonAtomic = [editor](GCancellable* cancel) { return editor->nonAtomic(cancel); };
        engine.apply = [editor](const std::vector<DocumentEdits::Change>& batch, GCancellable* cancel) { editor->applyAll(batch, cancel); };
        return engine;
    }

    bool productionConnection() const {
        if (!saved || !connectionLibrary() || saved->activeConnection().empty()) return false;
        const auto item = connectionLibrary()->find(saved->activeConnection());
        return item && item->production;
    }

    // Runs once the view's operation (if any) has finished.
    void afterOperation(std::function<void()> next) {
        struct Pending { MongoView* view; std::function<void()> next; };
        g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, +[](gpointer data) -> gboolean {
            auto pending = static_cast<Pending*>(data);
            if (pending->view->operation) return G_SOURCE_CONTINUE;
            pending->next();
            return G_SOURCE_REMOVE;
        }, new Pending{this, std::move(next)}, +[](gpointer data) { delete static_cast<Pending*>(data); });
    }

    void run(const char* message, std::function<void(GCancellable*)> work, std::function<void()> complete) {
        if (operation) return;
        operation.reset(g_cancellable_new());
        controls();
        gtk_label_set_text(GTK_LABEL(notice), message);
        g_application_hold(app);
        auto task = g_task_new(pageRoot, operation.get(), +[](GObject*, GAsyncResult* result, gpointer data) {
            auto view = static_cast<MongoView*>(data);
            auto state = static_cast<Operation*>(g_task_get_task_data(G_TASK(result)));
            const bool cancelled = g_cancellable_is_cancelled(view->operation.get());
            if (cancelled) gtk_label_set_text(GTK_LABEL(view->notice), "MongoDB operation stopped.");
            else if (!state->error.empty()) gtk_label_set_text(GTK_LABEL(view->notice), state->error.c_str());
            else state->complete();
            view->operation.reset();
            view->controls();
            g_application_release(view->app);
        }, this);
        g_task_set_task_data(task, new Operation{std::move(work), std::move(complete), {}},
            +[](gpointer data) { delete static_cast<Operation*>(data); });
        g_task_run_in_thread(task, +[](GTask* task, gpointer, gpointer data, GCancellable* cancellable) {
            auto state = static_cast<Operation*>(data);
            try { if (!g_cancellable_is_cancelled(cancellable)) state->work(cancellable); }
            catch (const std::exception& error) { state->error = error.what(); }
            g_task_return_boolean(task, true);
        });
        g_object_unref(task);
    }

    bool matchesObject(const char* name) const {
        if (objectFilter.empty()) return true;
        const std::unique_ptr<char, decltype(&g_free)> folded(g_utf8_casefold(name, -1), g_free);
        return std::string_view(folded.get()).find(objectFilter) != std::string_view::npos;
    }

    void syncQueryModes() {
        auto picker = GTK_DROP_DOWN(mode);
        auto choices = GTK_STRING_LIST(gtk_drop_down_get_model(picker));
        const auto selected = index(collections);
        const bool view = selected >= 0 && sources.at(selected).view;
        const auto count = g_list_model_get_n_items(G_LIST_MODEL(choices));
        if (view && count == 4) {
            if (queryMode >= 2) gtk_drop_down_set_selected(picker, 0);
            gtk_string_list_splice(choices, 2, 2, nullptr);
        } else if (!view && count == 2) {
            gtk_string_list_splice(choices, 2, 0, operationChoices + 2);
        }
    }

    void updateCatalogFilter() {
        const std::unique_ptr<char, decltype(&g_free)> input(g_strdup(gtk_editable_get_text(GTK_EDITABLE(objectSearch))), g_free);
        const std::unique_ptr<char, decltype(&g_free)> folded(g_utf8_casefold(g_strstrip(input.get()), -1), g_free);
        objectFilter = folded.get();
        auto list = GTK_LIST_BOX(collections);
        gtk_list_box_invalidate_filter(list);
        if (auto row = gtk_list_box_get_selected_row(list); row && !gtk_widget_get_child_visible(GTK_WIDGET(row))) {
            gtk_list_box_unselect_row(list, row);
            clearDocuments();
        }
        const bool any = std::ranges::any_of(sources, [this](const auto& source) { return matchesObject(source.name.c_str()); });
        gtk_label_set_text(GTK_LABEL(catalogEmpty), sources.empty() ? "No readable collections or views." : "No matching objects.");
        gtk_widget_set_visible(catalogEmptyCard, session && !any);
        controls();
    }

    void showCollections(std::vector<MongoWorkspace::Source> values, const std::string& prior = {}) {
        const auto old = std::ranges::find(sources, prior, &MongoWorkspace::Source::name);
        const bool priorWasView = old != sources.end() && old->view;
        repopulating = true;
        while (auto child = gtk_widget_get_first_child(collections)) gtk_list_box_remove(GTK_LIST_BOX(collections), child);
        sources = std::move(values);
        std::stable_partition(sources.begin(), sources.end(), [](const auto& source) { return !source.view; });
        for (const auto& source : sources) {
            auto item = label(source.name);
            g_object_set_data(G_OBJECT(item), "mongo-is-view", GINT_TO_POINTER(source.view));
            gtk_list_box_append(GTK_LIST_BOX(collections), item);
        }
        const auto previous = std::ranges::find(sources, prior, &MongoWorkspace::Source::name);
        if (previous != sources.end() && matchesObject(previous->name.c_str())) {
            gtk_list_box_select_row(GTK_LIST_BOX(collections), gtk_list_box_get_row_at_index(GTK_LIST_BOX(collections), previous - sources.begin()));
            if (previous->view != priorWasView) clearDocuments();
        } else clearDocuments();
        syncQueryModes();
        repopulating = false;
        updateCatalogFilter();
    }

    void resetQueryDrafts() {
        gtk_drop_down_set_selected(GTK_DROP_DOWN(mode), 0);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(documentOrder), 0);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(scope), 0);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(stageNumber), 1);
        filterDraft = "{}";
        pipelineDraft = "[]";
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(query)), filterDraft.c_str(), -1);
    }

    void connectToMongo() {
        if (operation || (edits && edits->blocksSwitch())) return;
        struct Connection { std::shared_ptr<MongoWorkspace> session; std::vector<MongoWorkspace::Source> sources; };
        auto result = std::make_shared<Connection>();
        std::string address = gtk_editable_get_text(GTK_EDITABLE(endpoint));
        std::string name = gtk_editable_get_text(GTK_EDITABLE(database));
        run("Connecting to MongoDB…", [result, address, name](GCancellable* cancel) {
            result->session = std::make_shared<MongoWorkspace>(address, name);
            result->sources = result->session->refreshCollections(cancel);
        }, [this, result, address, name] {
            const bool switching = session != nullptr;
            session = result->session;
            documentEditor = std::make_shared<MongoDocumentEdits>(session);
            if (edits) edits->reset();
            sessionAddress = address;
            sessionDatabase = name;
            gtk_editable_set_text(GTK_EDITABLE(endpoint), "");
            gtk_editable_set_text(GTK_EDITABLE(database), "");
            gtk_editable_set_text(GTK_EDITABLE(objectSearch), "");
            gtk_label_set_text(GTK_LABEL(state), (session->name() + " · Read-only").c_str());
            showCollections(std::move(result->sources));
            if (switching) resetQueryDrafts();
            gtk_label_set_text(GTK_LABEL(notice), sources.empty() ? "No collections or views are visible to this MongoDB role." :
                "Select a collection or view to preview documents.");
            announceConnected(address, session->name());
        });
    }

    void refreshCollections() {
        if (!session) return;
        const auto selected = index(collections);
        const auto prior = selected >= 0 ? sources.at(selected).name : std::string{};
        auto result = std::make_shared<std::vector<MongoWorkspace::Source>>();
        run("Refreshing collections…", [current = session, result](GCancellable* cancel) {
            *result = current->refreshCollections(cancel);
        }, [this, result, prior] {
            showCollections(std::move(*result), prior);
            gtk_label_set_text(GTK_LABEL(notice), "Collections and views refreshed.");
        });
    }

    std::string queryText() const {
        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(query));
        GtkTextIter first, last;
        gtk_text_buffer_get_bounds(buffer, &first, &last);
        std::unique_ptr<char, decltype(&g_free)> text(gtk_text_buffer_get_text(buffer, &first, &last, false), g_free);
        return text.get();
    }

    void readDocuments(std::optional<std::vector<int32_t>> requestedPages = {}) {
        const auto selection = index(collections);
        if (operation || !session || selection < 0) return;
        const auto& source = sources.at(selection);
        if (source.view && queryMode >= 2) return;
        const bool aggregate = queryMode == 1, indexes = queryMode == 2, validation = queryMode == 3;
        const auto order = selectedOrder();
        const bool find = queryMode == 0;
        const bool canPage = find && !source.view && order != MongoWorkspace::DocumentOrder::server;
        auto pages = canPage ? requestedPages.value_or(std::vector<int32_t>{0}) : std::vector<int32_t>{};
        const auto offset = pages.empty() ? 0 : pages.back();
        const auto aggregation = currentAggregation();
        const auto& input = aggregation.pipeline;
        std::optional<MongoWorkspace::StagePreview> stage;
        std::string previewLabel;
        if (aggregate && aggregation.stage > 0) {
            stage = MongoWorkspace::StagePreview{aggregation.stage, aggregation.scope == 2};
            previewLabel = aggregation.title() + " · ";
        }
        auto result = std::make_shared<MongoWorkspace::Preview>();
        const auto name = source.name;
        run(validation ? "Reading MongoDB validation…" : indexes ? "Reading MongoDB indexes…" : "Reading MongoDB documents…",
            [current = session, result, name, input, aggregate, stage, indexes, validation, order, offset](GCancellable* cancel) {
            if (validation) *result = current->validation(name, cancel);
            else *result = indexes ? current->indexes(name, cancel) : current->read(name, input, aggregate, stage, order, offset, cancel);
        }, [this, result, name, aggregation, aggregate, pages = std::move(pages), find, canPage, order, previewLabel, indexes, validation] {
            pageStarts = pages;
            appliedFilter = find ? aggregation.pipeline : "";
            appliedOrder = find ? std::optional(order) : std::nullopt;
            appliedAggregation = aggregate ? std::optional(aggregation) : std::nullopt;
            showDocuments(std::move(*result));
            if (validation) {
                const auto message = (preview.documents.empty() ? "No validation rules or settings configured for " : "Validation settings for ") + name + ".";
                gtk_label_set_text(GTK_LABEL(notice), message.c_str());
                return;
            }
            const auto message = name + " · " + previewLabel + std::to_string(preview.documents.size()) + (indexes ? " indexes" : " documents") +
                (preview.limited ? (canPage ? " · More documents available" : " · Preview limited") : "");
            gtk_label_set_text(GTK_LABEL(notice), message.c_str());
        });
    }

    void clearDocuments() {
        pageStarts.clear();
        appliedFilter.clear();
        appliedOrder.reset();
        appliedAggregation.reset();
        showDocuments({});
    }

    void showDocuments(MongoWorkspace::Preview rows) {
        preview = std::move(rows);
        while (auto child = gtk_widget_get_first_child(documents)) gtk_list_box_remove(GTK_LIST_BOX(documents), child);
        for (const auto& document : preview.documents) gtk_list_box_append(GTK_LIST_BOX(documents), documentCard(document));
        if (!preview.documents.empty())
            gtk_list_box_select_row(GTK_LIST_BOX(documents), gtk_list_box_get_row_at_index(GTK_LIST_BOX(documents), 0));
        showDetails();
    }

    // Canonical Extended JSON scalars, shortened for reading: {"$numberInt": "4"} -> 4, {"$oid": "…"} -> ObjectId("…").
    static std::string displayValue(const std::string& type, const std::string& value) {
        if (!value.starts_with("{") || value.find("\"$") == std::string::npos) return value;
        const auto close = value.rfind('"');
        const auto open = close == std::string::npos || close == 0 ? std::string::npos : value.rfind('"', close - 1);
        if (open == std::string::npos) return value;
        const auto inner = value.substr(open + 1, close - open - 1);
        if (type == "ObjectId") return "ObjectId(\"" + inner + "\")";
        if (type == "Int32" || type == "Int64" || type == "Double" || type == "Decimal128") return inner;
        return value;
    }

    static const char* valueTone(const std::string& type) {
        if (type == "String") return "value-string";
        if (type == "Int32" || type == "Int64" || type == "Double" || type == "Decimal128" || type == "Boolean") return "value-number";
        if (type == "ObjectId" || type == "Date" || type == "Timestamp") return "value-object";
        return "value-plain";
    }

    // One row of the typed field tree: key, value coloured by type, and the type as a tag on the right.
    static GtkWidget* fieldRow(const MongoWorkspace::ViewField& value, const std::string& shown, int depth) {
        auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        gtk_widget_add_css_class(row, "field-row");
        gtk_widget_set_margin_start(row, depth * 24);
        auto key = label(value.name);
        gtk_widget_add_css_class(key, "field-key");
        gtk_box_append(GTK_BOX(row), key);
        auto text = label(shown);
        gtk_widget_add_css_class(text, valueTone(value.type));
        gtk_label_set_ellipsize(GTK_LABEL(text), PANGO_ELLIPSIZE_END);
        gtk_label_set_selectable(GTK_LABEL(text), true);
        gtk_widget_set_hexpand(text, true);
        gtk_box_append(GTK_BOX(row), text);
        if (!value.type.empty()) {
            auto tag = gtk_label_new(value.type.c_str());
            gtk_widget_add_css_class(tag, "type-tag");
            gtk_widget_set_valign(tag, GTK_ALIGN_CENTER);
            gtk_box_append(GTK_BOX(row), tag);
        }
        return row;
    }

    static void fields(GtkWidget* parent, const std::vector<MongoWorkspace::ViewField>& values, int depth) {
        for (const auto& value : values) {
            if (value.children.empty()) {
                gtk_box_append(GTK_BOX(parent), fieldRow(value, displayValue(value.type, value.value), depth));
                continue;
            }
            const auto count = std::to_string(value.children.size());
            const auto summary = value.type == "Array" ? "[" + count + " items]" : "{" + count + " fields}";
            auto branch = gtk_expander_new(nullptr);
            gtk_widget_add_css_class(branch, "field-branch");
            gtk_expander_set_label_widget(GTK_EXPANDER(branch), fieldRow(value, summary, 0));
            gtk_widget_set_margin_start(branch, depth * 24);
            auto children = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
            fields(children, value.children, 1);
            gtk_expander_set_child(GTK_EXPANDER(branch), children);
            gtk_expander_set_expanded(GTK_EXPANDER(branch), value.type != "Array");
            gtk_box_append(GTK_BOX(parent), branch);
        }
    }

    // How a document reads in the list and the inspector: its _id, a title from its first values, and a summary.
    struct Summary { std::string id, title, summary; };
    static Summary summarize(const MongoWorkspace::Document& document) {
        Summary result;
        std::vector<std::string> values;
        try {
            for (const auto& value : MongoWorkspace::inspect(document.json)) {
                if (value.name == "_id") { result.id = value.children.empty() ? displayValue(value.type, value.value) : value.type; continue; }
                if (!value.children.empty()) {
                    // A nested object's first scalar ("destination.city") reads well in a title.
                    for (const auto& child : value.children)
                        if (child.children.empty() && child.type == "String") { values.push_back(displayValue(child.type, child.value)); break; }
                    continue;
                }
                values.push_back(displayValue(value.type, value.value));
            }
        } catch (const std::exception&) {}
        for (auto& text : values)
            if (text.size() >= 2 && text.front() == '"' && text.back() == '"') text = text.substr(1, text.size() - 2);
        if (result.id.starts_with("ObjectId(\"")) result.id = result.id.substr(10, result.id.size() - 12);
        const auto cleanTitle = displayValue("ObjectId", document.title);
        result.title = document.title;
        if (cleanTitle.starts_with("ObjectId(") || document.title.find("\"$") != std::string::npos) {
            result.title.clear();
            for (size_t index = 0; index < values.size() && index < 2; ++index) result.title += (index ? " · " : "") + values[index];
            if (result.title.empty()) result.title = result.id;
        }
        for (size_t index = 2; index < values.size() && index < 4; ++index) result.summary += (index > 2 ? " · " : "") + values[index];
        return result;
    }

    // A document card for the list: its _id (mono), its title and a short summary of the next values.
    static GtkWidget* documentCard(const MongoWorkspace::Document& document) {
        auto card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
        gtk_widget_add_css_class(card, "document-card");
        const auto [id, heading, summary] = summarize(document);
        auto identifier = label(id.empty() ? "No _id" : id);
        gtk_widget_add_css_class(identifier, "document-id");
        gtk_label_set_ellipsize(GTK_LABEL(identifier), PANGO_ELLIPSIZE_END);
        auto title = label(heading);
        gtk_widget_add_css_class(title, "document-title");
        gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
        auto line = label(summary);
        gtk_widget_add_css_class(line, "document-summary");
        gtk_label_set_ellipsize(GTK_LABEL(line), PANGO_ELLIPSIZE_END);
        gtk_box_append(GTK_BOX(card), identifier);
        gtk_box_append(GTK_BOX(card), title);
        if (!summary.empty()) gtk_box_append(GTK_BOX(card), line);
        return card;
    }

    void showDetails() {
        clear(details);
        clear(documentFacts);
        const auto selected = index(documents);
        gtk_label_set_text(GTK_LABEL(documentTitle), "No document selected");
        if (selected >= 0 && static_cast<size_t>(selected) < preview.documents.size()) {
            const auto& document = preview.documents[selected];
            gtk_label_set_text(GTK_LABEL(documentTitle), summarize(document).title.c_str());
            try {
                const auto values = MongoWorkspace::inspect(document.json);
                fields(details, values, 0);
                std::string nested, arrays;
                for (const auto& value : values) {
                    if (value.children.empty()) continue;
                    auto& list = value.type == "Array" ? arrays : nested;
                    if (!list.empty()) list += ", ";
                    list += value.name + (value.type == "Array" ? " · " + std::to_string(value.children.size()) + " items" : "");
                }
                gtk_box_append(GTK_BOX(documentFacts), fact("Top-level fields", std::to_string(values.size())));
                if (!nested.empty()) gtk_box_append(GTK_BOX(documentFacts), fact("Nested objects", nested));
                if (!arrays.empty()) gtk_box_append(GTK_BOX(documentFacts), fact("Arrays", arrays));
                gtk_box_append(GTK_BOX(documentFacts), fact("Size", std::to_string(document.json.size()) + " bytes as Extended JSON"));
            } catch (const std::exception& error) { gtk_box_append(GTK_BOX(details), label(error.what())); }
        }
        announceSource();
        controls();
    }

    // The object header: database, collection or view, and what the last read returned.
    void announceSource() {
        const auto selected = index(collections);
        if (!session || selected < 0 || static_cast<size_t>(selected) >= sources.size()) {
            announceObject({});
            return;
        }
        const auto& source = sources[selected];
        std::string meta;
        if (!preview.documents.empty() || appliedOrder || appliedAggregation) {
            const auto count = preview.documents.size();
            meta = std::to_string(count) + (preview.limited ? "+" : "") +
                (queryMode == 2 ? (count == 1 ? " index" : " indexes") : count == 1 ? " document" : " documents") + " shown";
        }
        announceObject({session->name(), source.name, source.view ? "View" : "Collection", meta});
    }

public:
    bool verifyWorkspaceControls() {
        if (gtk_widget_get_visible(stageControls) || !gtk_widget_get_visible(orderControls)) return false;
        showCollections({{"shipment_summary", true}, {"shipments", false}});
        auto list = GTK_LIST_BOX(collections);
        auto ordinary = gtk_list_box_get_row_at_index(list, 0);
        auto view = gtk_list_box_get_row_at_index(list, 1);
        const auto ordinaryHeader = ordinary ? gtk_list_box_row_get_header(ordinary) : nullptr;
        const auto viewHeader = view ? gtk_list_box_row_get_header(view) : nullptr;
        if (!GTK_IS_LABEL(ordinaryHeader) || !GTK_IS_LABEL(viewHeader) ||
            g_strcmp0(gtk_label_get_text(GTK_LABEL(ordinaryHeader)), "Collections") != 0 ||
            g_strcmp0(gtk_label_get_text(GTK_LABEL(viewHeader)), "Views") != 0) return false;
        gtk_editable_set_text(GTK_EDITABLE(objectSearch), " SUMMARY ");
        const bool filtered = !gtk_widget_get_child_visible(GTK_WIDGET(ordinary)) && gtk_widget_get_child_visible(GTK_WIDGET(view));
        gtk_editable_set_text(GTK_EDITABLE(objectSearch), "");
        auto modes = gtk_drop_down_get_model(GTK_DROP_DOWN(mode));
        gtk_list_box_select_row(list, ordinary);
        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(query));
        gtk_text_buffer_set_text(buffer, R"({"state":"ready"})", -1);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(mode), 3);
        gtk_list_box_select_row(list, view);
        if (g_list_model_get_n_items(modes) != 2 || queryMode != 0 || queryText() != R"({"state":"ready"})") return false;
        gtk_drop_down_set_selected(GTK_DROP_DOWN(mode), 1);
        gtk_text_buffer_set_text(buffer, R"([{"$limit":5}])", -1);
        showDocuments({{{"Previous view result", R"({"state":"ready"})"}}, false});
        showCollections({{"shipment_summary", false}, {"shipments", false}}, "shipment_summary");
        if (g_list_model_get_n_items(modes) != 4 || queryMode != 1 || queryText() != R"([{"$limit":5}])" ||
            !preview.documents.empty() || gtk_widget_get_sensitive(copy)) return false;
        showCollections({});
        gtk_drop_down_set_selected(GTK_DROP_DOWN(mode), 0);
        gtk_text_buffer_set_text(buffer, R"({"state":"received"})", -1);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(documentOrder), 2);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(mode), 1);
        const bool aggregate = gtk_widget_get_visible(stageControls) && !gtk_widget_get_visible(stageField) &&
            !gtk_widget_get_visible(orderControls);
        gtk_text_buffer_set_text(buffer, R"([{"$match":{}}])", -1);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(scope), 1);
        const bool input = gtk_widget_get_visible(stageField);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(scope), 2);
        const bool output = gtk_widget_get_visible(stageField);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(scope), 0);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(mode), 2);
        const bool indexes = !gtk_widget_get_visible(queryEditor) && !gtk_widget_get_visible(stageControls) &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(resultHeading)), "Indexes") == 0 &&
            g_strcmp0(gtk_button_get_label(GTK_BUTTON(execute)), "Load indexes") == 0;
        gtk_drop_down_set_selected(GTK_DROP_DOWN(mode), 3);
        const bool validation = !gtk_widget_get_visible(queryEditor) && !gtk_widget_get_visible(stageControls) &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(resultHeading)), "Validation") == 0 &&
            g_strcmp0(gtk_button_get_label(GTK_BUTTON(execute)), "Load validation") == 0;
        gtk_drop_down_set_selected(GTK_DROP_DOWN(mode), 1);
        const bool pipelineKept = queryText() == R"([{"$match":{}}])";
        gtk_drop_down_set_selected(GTK_DROP_DOWN(mode), 0);
        const bool controlsMatch = filtered && aggregate && input && output && indexes && validation && pipelineKept && queryText() == R"({"state":"received"})" &&
            gtk_widget_get_visible(orderControls) && gtk_drop_down_get_selected(GTK_DROP_DOWN(documentOrder)) == 2 &&
            gtk_widget_get_visible(queryEditor) && !gtk_widget_get_visible(stageField) &&
            !gtk_widget_get_visible(stageControls) && !gtk_widget_get_sensitive(execute);
        if (!controlsMatch) return false;

        // Malformed Extended JSON is rejected locally before the driver opens a connection.
        session = std::make_shared<MongoWorkspace>("mongodb://127.0.0.1:1/preview_fixture", "");
        showCollections({{"shipments", false}}, "shipments");
        showDocuments({{{"Previous document", R"({"state":"received"})"}}, true});
        pageStarts = {0, 50};
        appliedFilter = queryText();
        appliedOrder = selectedOrder();
        gtk_text_buffer_set_text(buffer, "{", -1);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(documentOrder), 1);
        const auto awaitOperation = [this] {
            const auto deadline = g_get_monotonic_time() + 3 * G_TIME_SPAN_SECOND;
            while (operation && g_get_monotonic_time() < deadline) {
                if (!g_main_context_iteration(nullptr, false)) g_usleep(1000);
            }
            return !operation;
        };
        if (!awaitOperation()) return false;
        const bool retained = g_strcmp0(gtk_label_get_text(GTK_LABEL(notice)), "Enter valid MongoDB Extended JSON.") == 0 &&
            preview.documents.size() == 1 && preview.documents.front().title == "Previous document" &&
            pageStarts == std::vector<int32_t>{0, 50};
        gtk_text_buffer_set_text(buffer, appliedFilter.c_str(), -1);
        const bool previousRead = g_strcmp0(gtk_label_get_text(GTK_LABEL(resultHeading)), "Documents · Previous read") == 0 &&
            !gtk_widget_get_sensitive(previousPage) && !gtk_widget_get_sensitive(nextPage) && gtk_widget_get_sensitive(copy);
        auto current = session;
        gtk_editable_set_text(GTK_EDITABLE(endpoint), "https://127.0.0.1/");
        if (!gtk_widget_get_sensitive(connect) || g_strcmp0(gtk_button_get_label(GTK_BUTTON(connect)), "Switch connection") != 0)
            return false;
        gtk_window_set_focus(window, nullptr);
        connectToMongo();
        if (!awaitOperation()) return false;
        const bool switchRejected = session == current && preview.documents.size() == 1 &&
            preview.documents.front().title == "Previous document" &&
            g_str_has_prefix(gtk_label_get_text(GTK_LABEL(notice)), "Enter a mongodb://");
        gtk_drop_down_set_selected(GTK_DROP_DOWN(mode), 1);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(scope), 2);
        gtk_text_buffer_set_text(buffer, R"([{"$match":{}}])", -1);
        appliedAggregation = currentAggregation();
        showDocuments({{{"Previous stage output", "{}"}}, false});
        const auto matchesHeading = [this](const char* expected) { return g_strcmp0(gtk_label_get_text(GTK_LABEL(resultHeading)), expected) == 0; };
        const bool stageOutput = matchesHeading("Aggregation · Stage 1 output");
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(stageNumber), 2);
        readDocuments();
        if (!awaitOperation()) return false;
        const bool retainedStage = matchesHeading("Aggregation · Stage 1 output · Previous read") &&
            preview.documents.size() == 1 && preview.documents.front().title == "Previous stage output";
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(stageNumber), 1);
        const bool restoredStage = matchesHeading("Aggregation · Stage 1 output");
        gtk_drop_down_set_selected(GTK_DROP_DOWN(scope), 1);
        gtk_text_buffer_set_text(buffer, "[", -1);
        readDocuments();
        if (!operation) return false;
        g_cancellable_cancel(operation.get());
        if (!awaitOperation()) return false;
        const bool cancelledStage = matchesHeading("Aggregation · Stage 1 output · Previous read") &&
            preview.documents.size() == 1 && g_strcmp0(gtk_label_get_text(GTK_LABEL(notice)), "MongoDB operation stopped.") == 0;
        session.reset();
        showCollections({});
        return retained && previousRead && switchRejected && stageOutput && retainedStage && restoredStage && cancelledStage;
    }

    bool verifyLiveAggregation(const auto& awaitOperation, const char* fixture) {
        if (!g_regex_match_simple(R"(\Amongodb://cowboy_reader:cowboy-mongo-fixture@127\.0\.0\.1:[0-9]+/cowboy_mongo_fixture\z)",
                                  fixture, G_REGEX_DEFAULT, G_REGEX_MATCH_DEFAULT)) return false;
        const auto wait = [&] { return awaitOperation([this] { return operation != nullptr; }); };
        const auto click = [&](GtkWidget* control) {
            if (!gtk_widget_get_sensitive(control)) return false;
            g_signal_emit_by_name(control, "clicked");
            return wait();
        };
        const auto headingIs = [&](const char* text) { return g_strcmp0(gtk_label_get_text(GTK_LABEL(resultHeading)), text) == 0; };
        gtk_editable_set_text(GTK_EDITABLE(endpoint), fixture);
        if (!click(connect) || !session ||
            g_strcmp0(gtk_label_get_text(GTK_LABEL(state)), "cowboy_mongo_fixture · Read-only") != 0) return false;
        const auto source = std::ranges::find(sources, "shipments", &MongoWorkspace::Source::name);
        if (source == sources.end()) return false;
        gtk_drop_down_set_selected(GTK_DROP_DOWN(mode), 0);
        auto editor = gtk_text_view_get_buffer(GTK_TEXT_VIEW(query));
        gtk_text_buffer_set_text(editor, "{}", -1);
        gtk_list_box_select_row(GTK_LIST_BOX(collections),
            gtk_list_box_get_row_at_index(GTK_LIST_BOX(collections), std::distance(sources.begin(), source)));
        if (!wait() || preview.documents.empty()) return false;
        // Document edits: off on the open collection, on and off again without staging anything (README, MongoDB).
        if (!edits->verifyToggle(wait, "shipments", [this] { return std::string(gtk_label_get_text(GTK_LABEL(notice))); })) {
            g_printerr("MongoDB document edit toggle regression.\n");
            return false;
        }
        gtk_drop_down_set_selected(GTK_DROP_DOWN(mode), 1);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(documentOrder), 1);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(scope), 2);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(stageNumber), 1);
        gtk_text_buffer_set_text(editor, R"([{"$match":{"state":"received"}}])", -1);
        if (!click(execute) || preview.documents.size() != 1 || !headingIs("Aggregation · Stage 1 output")) return false;
        const auto result = preview.documents.front().json;
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(stageNumber), 2);
        if (!headingIs("Aggregation · Stage 1 output · Previous read") || !click(execute) ||
            !headingIs("Aggregation · Stage 1 output · Previous read") ||
            g_strcmp0(gtk_label_get_text(GTK_LABEL(notice)), "Choose a stage number in the current pipeline.") != 0 ||
            preview.documents.size() != 1 || preview.documents.front().json != result) return false;
        gtk_drop_down_set_selected(GTK_DROP_DOWN(scope), 0);
        if (!click(execute) || !headingIs("Aggregation · Full pipeline") ||
            preview.documents.size() != 1 || preview.documents.front().json != result) return false;

        const auto current = session;
        const auto draft = queryText();
        gtk_editable_set_text(GTK_EDITABLE(endpoint), fixture);
        g_signal_emit_by_name(connect, "clicked");
        if (!operation) return false;
        g_cancellable_cancel(operation.get());
        if (!wait() || session != current || index(collections) < 0 || queryText() != draft ||
            preview.documents.size() != 1 || preview.documents.front().json != result) return false;

        if (!click(connect) || !session || session == current || index(collections) >= 0 || !preview.documents.empty() ||
            queryMode != 0 || selectedOrder() != MongoWorkspace::DocumentOrder::server || queryText() != "{}" ||
            gtk_drop_down_get_selected(GTK_DROP_DOWN(scope)) != 0 ||
            gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(stageNumber)) != 1) return false;
        gtk_drop_down_set_selected(GTK_DROP_DOWN(mode), 1);
        return queryText() == "[]";
    }

    MongoView(GtkWindow* window, GApplication* application, EngineConnectionLibrary* library = nullptr)
        : EnginePage(library), window(window), app(application) {}

    // Leaving the page keeps the session, as closing the old window did; a running read is stopped first.
    bool requestClose() {
        if (!operation) {
            gtk_editable_set_text(GTK_EDITABLE(endpoint), "");
            return true;
        }
        g_cancellable_cancel(operation.get());
        gtk_label_set_text(GTK_LABEL(notice), "Stopping MongoDB preview. Leave again when it finishes.");
        controls();
        return false;
    }

    void connectAddress(const std::string& address) {
        if (operation) return;
        gtk_editable_set_text(GTK_EDITABLE(endpoint), address.c_str());
        gtk_editable_set_text(GTK_EDITABLE(database), "");
        connectToMongo();
    }

    void show() {
        // Connection controls; the shell shows them from the sidebar's connection menu.
        state = label("Disconnected · Read-only");
        auto connection = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        endpoint = gtk_password_entry_new();
        g_object_set(endpoint, "placeholder-text", "mongodb://host:27017/database", nullptr);
        gtk_widget_set_hexpand(endpoint, true);
        gtk_accessible_update_property(GTK_ACCESSIBLE(endpoint), GTK_ACCESSIBLE_PROPERTY_LABEL, "MongoDB connection URI", -1);
        database = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(database), "Database override");
        gtk_accessible_update_property(GTK_ACCESSIBLE(database), GTK_ACCESSIBLE_PROPERTY_LABEL, "Database override", -1);
        gtk_box_append(GTK_BOX(connection), endpoint);
        gtk_box_append(GTK_BOX(connection), database);
        connect = button(connection, "Connect", G_CALLBACK(+[](MongoView* view) { view->connectToMongo(); }), this);
        disconnect = button(connection, "Disconnect", G_CALLBACK(+[](MongoView* view) {
            if (view->edits && view->edits->blocksSwitch()) return;
            view->session.reset();
            view->documentEditor.reset();
            if (view->edits) view->edits->reset();
            gtk_editable_set_text(GTK_EDITABLE(view->endpoint), "");
            gtk_editable_set_text(GTK_EDITABLE(view->database), "");
            view->showCollections({});
            gtk_editable_set_text(GTK_EDITABLE(view->objectSearch), "");
            view->resetQueryDrafts();
            gtk_label_set_text(GTK_LABEL(view->state), "Disconnected · Read-only");
            gtk_label_set_text(GTK_LABEL(view->notice), "Enter a MongoDB connection URI.");
            view->announceDisconnected();
            view->controls();
        }), this);
        gtk_widget_add_css_class(connect, "suggested-action");
        auto area = connectionArea(state, connection);
        attachSavedConnections("mongodb", {MongoWorkspace::splitPassword, MongoWorkspace::withPassword, MongoWorkspace::signsIn},
            [this](const std::string& address) { connectAddress(address); },
            [this] { return std::string(gtk_editable_get_text(GTK_EDITABLE(endpoint))); }, connection);
        notice = label("Enter a MongoDB connection URI.");
        gtk_label_set_wrap(GTK_LABEL(notice), true);
        gtk_box_append(GTK_BOX(area), notice);
        adoptNotice(notice);

        // Sidebar: find, then collections and views.
        auto explorer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_add_css_class(explorer, "sidebar-objects");
        gtk_box_append(GTK_BOX(explorer), capsLabel("Find"));
        objectSearch = gtk_search_entry_new();
        g_object_set(objectSearch, "placeholder-text", "Collections and views…", nullptr);
        gtk_editable_set_width_chars(GTK_EDITABLE(objectSearch), 8);
        gtk_widget_add_css_class(objectSearch, "find-field");
        gtk_box_append(GTK_BOX(explorer), objectSearch);
        catalogEmpty = label("No matching objects.");
        gtk_label_set_wrap(GTK_LABEL(catalogEmpty), true);
        gtk_label_set_xalign(GTK_LABEL(catalogEmpty), 0.5);
        catalogEmptyCard = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_add_css_class(catalogEmptyCard, "empty-state");
        gtk_box_append(GTK_BOX(catalogEmptyCard), rowdyArt("07-empty-search", 96));
        gtk_box_append(GTK_BOX(catalogEmptyCard), catalogEmpty);
        gtk_widget_set_visible(catalogEmptyCard, false);
        gtk_box_append(GTK_BOX(explorer), catalogEmptyCard);
        collections = gtk_list_box_new();
        gtk_widget_add_css_class(collections, "object-list");
        gtk_list_box_set_filter_func(GTK_LIST_BOX(collections), +[](GtkListBoxRow* row, gpointer data) -> gboolean {
            auto view = static_cast<MongoView*>(data);
            return view->matchesObject(gtk_label_get_text(GTK_LABEL(gtk_list_box_row_get_child(row))));
        }, this, nullptr);
        gtk_list_box_set_header_func(GTK_LIST_BOX(collections), +[](GtkListBoxRow* row, GtkListBoxRow* before, gpointer) {
            if (!before || isView(row) != isView(before)) {
                if (!gtk_list_box_row_get_header(row)) {
                    auto header = uppercaseLabel(label(isView(row) ? "Views" : "Collections"));
                    gtk_widget_add_css_class(header, "caps");
                    gtk_widget_add_css_class(header, "group-caption");
                    gtk_list_box_row_set_header(row, header);
                }
            } else gtk_list_box_row_set_header(row, nullptr);
        }, nullptr, nullptr);
        gtk_box_append(GTK_BOX(explorer), scroll(collections, 115));
        refresh = button(explorer, "Refresh collections", G_CALLBACK(+[](MongoView* view) { view->refreshCollections(); }), this);
        gtk_widget_add_css_class(refresh, "flat");
        auto serverButton = gtk_button_new_with_label("Server status");
        gtk_widget_add_css_class(serverButton, "flat");
        gtk_widget_set_tooltip_text(serverButton, "Version, uptime, connections and what is running on the server now");
        gtk_box_append(GTK_BOX(explorer), serverButton);
        g_signal_connect_swapped(serverButton, "clicked", G_CALLBACK(+[](MongoView* view) {
            if (!view->session) return;
            ServerWindow::open(GTK_WINDOW(view->window), "MongoDB", [address = view->sessionAddress, name = view->sessionDatabase](GCancellable* cancel) { return MongoWorkspace(address, name).serverStatus(cancel); });
        }), this);
        // Schema: field paths, presence and BSON types from a random sample (README, MongoDB schema).
        auto schemaButton = gtk_button_new_with_label("Schema");
        gtk_widget_add_css_class(schemaButton, "flat");
        gtk_widget_set_tooltip_text(schemaButton, "Every field in a sample of documents: how often it appears, its BSON types, and examples");
        gtk_box_append(GTK_BOX(explorer), schemaButton);
        g_signal_connect_swapped(schemaButton, "clicked", G_CALLBACK(+[](MongoView* view) {
            const auto selection = index(view->collections);
            if (!view->session || selection < 0) return;
            const auto collection = view->sources.at(selection).name;
            auto shape = std::make_shared<MongoSchema::Analysis>();
            InsightWindow::open(GTK_WINDOW(view->window), "MongoDB schema", collection + " · the shape of its documents",
                [address = view->sessionAddress, name = view->sessionDatabase, collection, shape](GCancellable* cancel) {
                    auto [documents, estimated] = MongoWorkspace(address, name).sample(collection, MongoSchema::sampleSize, cancel);
                    auto analysis = MongoSchema::analyze(documents);
                    auto report = MongoSchema::report(collection, analysis, estimated);
                    *shape = std::move(analysis);
                    return report;
                },
                [view, shape](const std::shared_ptr<InsightWindow::State>& state, const std::string& path) {
                    // A field opens the documents that have it (or its rarest type).
                    const auto field = std::ranges::find(shape->fields, path, &MongoSchema::Field::path);
                    if (field == shape->fields.end() || view->operation) return;
                    const auto filter = MongoSchema::filterFor(*field);
                    gtk_window_destroy(GTK_WINDOW(state->window));
                    gtk_drop_down_set_selected(GTK_DROP_DOWN(view->mode), 0);
                    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view->query)), filter.c_str(), -1);
                    view->readDocuments();
                });
        }), this);
        // Search: Atlas Search and Vector Search indexes, $search and $vectorSearch (README, MongoDB search).
        auto searchButton = gtk_button_new_with_label("Search");
        gtk_widget_add_css_class(searchButton, "flat");
        gtk_widget_set_tooltip_text(searchButton, "This collection's search and vector indexes, a $search for words or a $vectorSearch from a vector");
        gtk_box_append(GTK_BOX(explorer), searchButton);
        g_signal_connect_swapped(searchButton, "clicked", G_CALLBACK(+[](MongoView* view) {
            const auto selection = index(view->collections);
            if (!view->session || selection < 0 || view->sources.at(selection).view) return;
            const auto collection = view->sources.at(selection).name;
            SearchWindow::open(GTK_WINDOW(view->window), "MongoDB search", collection + " · Atlas Search and Vector Search", "Search index",
                "cold crate   or   [0.1, 0.2, 0.3]",
                [address = view->sessionAddress, name = view->sessionDatabase, collection](GCancellable* cancel, const std::string& target,
                        const std::string& text, bool run, std::vector<std::string>& targets) {
                    MongoWorkspace workspace(address, name);
                    const auto reading = workspace.searchIndexes(collection, cancel);
                    for (const auto& index : reading.indexes) targets.push_back(index.name);
                    const auto chosen = std::ranges::find(targets, target) != targets.end() ? target : targets.empty() ? "" : targets.front();
                    if (run && !chosen.empty()) {
                        const auto found = workspace.search(collection, *std::ranges::find(reading.indexes, chosen, &MongoSearch::Index::name), text, SearchHits::defaultLimit, cancel);
                        return MongoSearch::report(reading, &found, "");
                    }
                    return MongoSearch::report(reading, nullptr, "");
                });
        }), this);
        // Change stream, time series, validation rules, GridFS and index health (README, MongoDB views).
        MongoExtrasView::append(explorer, GTK_WINDOW(window), [this]() -> std::optional<MongoExtrasView::Target> {
            if (!session) return std::nullopt;
            MongoExtrasView::Target target{sessionAddress, sessionDatabase, "", false};
            if (const auto selection = index(collections); selection >= 0 && static_cast<size_t>(selection) < sources.size()) {
                target.collection = sources.at(selection).name;
                target.view = sources.at(selection).view;
            }
            return target;
        });
        sidebarRoot = explorer;

        // Content: Documents / Aggregation / Indexes / Validation, the filter row, then documents beside their fields.
        auto desk = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
        gtk_widget_add_css_class(desk, "engine-content");
        mode = gtk_drop_down_new_from_strings(operationChoices);
        gtk_accessible_update_property(GTK_ACCESSIBLE(mode), GTK_ACCESSIBLE_PROPERTY_LABEL, "Collection view", -1);
        gtk_box_append(GTK_BOX(desk), toolbarRow(dropDownTabs(mode), {mode}));
        StagedDocumentEdits::Host editHost;
        editHost.window = window;
        editHost.work = [this](const char* caption, std::function<void(GCancellable*)> background, std::function<void()> done) {
            run(caption, std::move(background), std::move(done));
        };
        editHost.idle = [this] { return !operation && session != nullptr; };
        editHost.say = [this](const std::string& message) { gtk_label_set_text(GTK_LABEL(notice), message.c_str()); };
        editHost.engine = [this] { return editEngine(); };
        editHost.connection = [this] { return documentEditor ? "MongoDB · " + documentEditor->target() : std::string(); };
        editHost.production = [this] { return productionConnection(); };
        editHost.collection = [this]() -> std::optional<std::string> {
            if (!collections) return std::nullopt;
            const auto selected = index(collections);
            if (queryMode != 0 || !session || selected < 0 || static_cast<size_t>(selected) >= sources.size()) return std::nullopt;
            return sources[selected].name;
        };
        editHost.selectedKey = [this]() -> std::optional<std::string> {
            if (!documents) return std::nullopt;
            const auto selected = index(documents);
            if (queryMode != 0 || selected < 0 || static_cast<size_t>(selected) >= preview.documents.size()) return std::nullopt;
            return MongoDocumentEdits::keyOf(preview.documents[selected].json);
        };
        editHost.reload = [this](const std::string& message) {
            // After the apply's operation has finished: read the page again, then say what happened.
            afterOperation([this, message] {
                if (queryMode == 0 && index(collections) >= 0)
                    readDocuments(pageStarts.empty() ? std::nullopt : std::optional(pageStarts));
                afterOperation([this, message] { gtk_label_set_text(GTK_LABEL(notice), message.c_str()); });
            });
        };
        edits = std::make_unique<StagedDocumentEdits>(std::move(editHost));
        gtk_box_append(GTK_BOX(desk), edits->widget());
        stageControls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        const char* scopes[] = {"Full pipeline", "Stage input", "Stage output", nullptr};
        scope = gtk_drop_down_new_from_strings(scopes);
        gtk_accessible_update_property(GTK_ACCESSIBLE(scope), GTK_ACCESSIBLE_PROPERTY_LABEL, "Preview", -1);
        stageField = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        stageNumber = gtk_spin_button_new_with_range(1, G_MAXINT, 1);
        gtk_accessible_update_property(GTK_ACCESSIBLE(stageNumber), GTK_ACCESSIBLE_PROPERTY_LABEL, "Stage number", -1);
        gtk_box_append(GTK_BOX(stageField), label("Stage number"));
        gtk_box_append(GTK_BOX(stageField), stageNumber);
        gtk_widget_set_visible(stageField, false);
        gtk_box_append(GTK_BOX(stageControls), scope);
        gtk_box_append(GTK_BOX(stageControls), stageField);
        gtk_box_append(GTK_BOX(desk), stageControls);
        gtk_widget_set_visible(stageControls, false);
        queryLabel = label("Extended JSON filter");
        gtk_widget_add_css_class(queryLabel, "fact-caption");
        gtk_box_append(GTK_BOX(desk), queryLabel);
        auto filterRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        query = gtk_text_view_new();
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(query), true);
        gtk_widget_add_css_class(query, "query-field");
        gtk_accessible_update_property(GTK_ACCESSIBLE(query), GTK_ACCESSIBLE_PROPERTY_LABEL, "Extended JSON query", -1);
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(query)), "{}", -1);
        queryEditor = scroll(query, 36);
        gtk_widget_add_css_class(queryEditor, "query-frame");
        gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(queryEditor), 120);
        gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(queryEditor), true);
        gtk_widget_set_vexpand(queryEditor, false);
        gtk_widget_set_hexpand(queryEditor, true);
        gtk_box_append(GTK_BOX(filterRow), queryEditor);
        orderControls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        const char* orders[] = {"Server order", "_id ↑", "_id ↓", nullptr};
        documentOrder = gtk_drop_down_new_from_strings(orders);
        gtk_accessible_update_property(GTK_ACCESSIBLE(documentOrder), GTK_ACCESSIBLE_PROPERTY_LABEL, "Document order", -1);
        gtk_widget_set_valign(documentOrder, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(orderControls), documentOrder);
        gtk_box_append(GTK_BOX(filterRow), orderControls);
        execute = button(filterRow, "Find", G_CALLBACK(+[](MongoView* view) { view->readDocuments(); }), this);
        gtk_widget_add_css_class(execute, "suggested-action");
        gtk_widget_set_valign(execute, GTK_ALIGN_START);
        cancel = button(filterRow, "Cancel", G_CALLBACK(+[](MongoView* view) {
            if (!view->operation) return;
            g_cancellable_cancel(view->operation.get());
            gtk_label_set_text(GTK_LABEL(view->notice), "Stopping MongoDB preview…");
            view->controls();
        }), this);
        gtk_widget_set_valign(cancel, GTK_ALIGN_START);
        cancelButton = cancel;
        gtk_box_append(GTK_BOX(desk), filterRow);
        auto resultBar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        resultHeading = label("Documents");
        gtk_widget_add_css_class(resultHeading, "fact-caption");
        gtk_widget_set_hexpand(resultHeading, true);
        gtk_box_append(GTK_BOX(resultBar), resultHeading);
        pager = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        previousPage = button(pager, "Previous page", G_CALLBACK(+[](MongoView* view) {
            if (!gtk_widget_get_sensitive(view->previousPage)) return;
            auto pages = view->pageStarts;
            pages.pop_back();
            view->readDocuments(std::move(pages));
        }), this);
        pageLabel = label("");
        gtk_box_append(GTK_BOX(pager), pageLabel);
        nextPage = button(pager, "Next page", G_CALLBACK(+[](MongoView* view) {
            if (!gtk_widget_get_sensitive(view->nextPage)) return;
            auto pages = view->pageStarts;
            pages.push_back(pages.back() + static_cast<int32_t>(view->preview.documents.size()));
            view->readDocuments(std::move(pages));
        }), this);
        for (auto tool : {previousPage, nextPage}) gtk_widget_add_css_class(tool, "tool");
        gtk_box_append(GTK_BOX(resultBar), pager);
        gtk_box_append(GTK_BOX(desk), resultBar);
        auto split = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_add_css_class(split, "card-table");
        gtk_widget_set_vexpand(split, true);
        documents = gtk_list_box_new();
        gtk_widget_add_css_class(documents, "document-list");
        auto documentScroll = scroll(documents, 110);
        gtk_widget_set_size_request(documentScroll, 300, -1);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(documentScroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        gtk_widget_add_css_class(documentScroll, "document-column");
        gtk_box_append(GTK_BOX(split), documentScroll);
        details = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_widget_add_css_class(details, "field-tree");
        auto detailScroll = scroll(details, 155);
        gtk_widget_set_hexpand(detailScroll, true);
        gtk_box_append(GTK_BOX(split), detailScroll);
        gtk_box_append(GTK_BOX(desk), split);
        auto root = desk;

        // Inspector: the selected document's shape, and Copy Extended JSON.
        auto inspector = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_box_append(GTK_BOX(inspector), capsLabel("Document"));
        documentTitle = label("No document selected");
        gtk_widget_add_css_class(documentTitle, "inspector-title");
        gtk_label_set_wrap(GTK_LABEL(documentTitle), true);
        gtk_box_append(GTK_BOX(inspector), documentTitle);
        documentFacts = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_box_append(GTK_BOX(inspector), documentFacts);
        auto inspectorActions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_add_css_class(inspectorActions, "inspector-actions");
        copy = button(inspectorActions, "Copy Extended JSON", G_CALLBACK(+[](MongoView* view) {
            const auto selected = index(view->documents);
            if (selected < 0 || static_cast<size_t>(selected) >= view->preview.documents.size()) return;
            gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(view->window)), view->preview.documents[selected].json.c_str());
            gtk_label_set_text(GTK_LABEL(view->notice), "Copied as Extended JSON.");
        }), this);
        gtk_widget_add_css_class(copy, "tool");
        gtk_box_append(GTK_BOX(inspector), inspectorActions);
        inspectorRoot = inspector;

        g_signal_connect(mode, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto view = static_cast<MongoView*>(data);
            if (view->queryMode == 0) view->filterDraft = view->queryText();
            if (view->queryMode == 1) view->pipelineDraft = view->queryText();
            view->queryMode = gtk_drop_down_get_selected(GTK_DROP_DOWN(view->mode));
            if (view->edits) view->edits->reset();
            const bool aggregate = view->queryMode == 1;
            const bool indexes = view->queryMode == 2;
            const bool validation = view->queryMode == 3;
            const bool showsQuery = !indexes && !validation;
            gtk_widget_set_visible(view->stageControls, aggregate);
            gtk_widget_set_visible(view->orderControls, view->queryMode == 0);
            gtk_widget_set_visible(view->queryLabel, showsQuery);
            gtk_widget_set_visible(view->queryEditor, showsQuery);
            gtk_button_set_label(GTK_BUTTON(view->execute), validation ? "Load validation" : indexes ? "Load indexes" : aggregate ? "Run" : "Find");
            gtk_label_set_text(GTK_LABEL(view->resultHeading), validation ? "Validation" : indexes ? "Indexes" : "Documents");
            gtk_label_set_text(GTK_LABEL(view->queryLabel), aggregate ? "Extended JSON pipeline" : "Extended JSON filter");
            if (showsQuery) gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view->query)),
                (aggregate ? view->pipelineDraft : view->filterDraft).c_str(), -1);
            view->clearDocuments();
            const auto selected = index(view->collections);
            if (!showsQuery && selected >= 0 && view->sources.at(selected).view)
                gtk_label_set_text(GTK_LABEL(view->notice), "Indexes and validation are available for collections.");
        }), this);
        g_signal_connect(documentOrder, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto view = static_cast<MongoView*>(data);
            if (view->queryMode != 0) return;
            view->controls();
            view->readDocuments();
        }), this);
        g_signal_connect(scope, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto view = static_cast<MongoView*>(data);
            const auto boundary = gtk_drop_down_get_selected(GTK_DROP_DOWN(view->scope));
            gtk_widget_set_visible(view->stageField, boundary == 1 || boundary == 2);
            view->controls();
        }), this);
        g_signal_connect_swapped(stageNumber, "value-changed", G_CALLBACK(+[](MongoView* view) { view->controls(); }), this);
        g_signal_connect(collections, "row-selected", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, gpointer data) {
            auto view = static_cast<MongoView*>(data);
            if (view->repopulating) return;
            if (view->edits) view->edits->reset();
            view->syncQueryModes();
            view->clearDocuments();
            view->controls();
            if (row) view->readDocuments();
        }), this);
        g_signal_connect_swapped(gtk_text_view_get_buffer(GTK_TEXT_VIEW(query)), "changed",
            G_CALLBACK(+[](MongoView* view) { view->controls(); }), this);
        g_signal_connect_swapped(endpoint, "changed", G_CALLBACK(+[](MongoView* view) { view->controls(); }), this);
        g_signal_connect_swapped(objectSearch, "changed", G_CALLBACK(+[](MongoView* view) { view->updateCatalogFilter(); }), this);
        g_signal_connect_swapped(documents, "row-selected", G_CALLBACK(+[](MongoView* view, GtkListBoxRow*) {
            view->showDetails();
        }), this);
        pageRoot = root;
        bindWorkspaceShortcuts(root, execute, cancel);
        controls();
    }
};
