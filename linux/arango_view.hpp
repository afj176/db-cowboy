#pragma once

#include "engine_page.hpp"
#include "engine_query.hpp"
#include "plan_steps.hpp"
#include "server_window.hpp"
#include "result_chart.hpp"
#include "workspace_shortcut.hpp"

#include "arango_workspace.hpp"
#include "arango_graph.hpp"
#include "insight_window.hpp"
#include "search_window.hpp"
#include "sql_highlighter.hpp"
#include "arango_document_edits.hpp"
#include "document_edits_view.hpp"

#include <adwaita.h>
#include <gtk/gtk.h>
#include <functional>
#include <optional>

class ArangoView : public EnginePage {
    struct Work { std::function<void(GCancellable*)> perform; std::function<void()> show; std::string error; };
    GtkWindow* window;
    GApplication* app;
    GtkWidget *address{}, *identity{}, *notice{}, *collections{}, *graphs{}, *documents{}, *inspector{}, *heading{};
    GtkWidget *connect{}, *disconnect{}, *refresh{}, *loadGraphs{}, *field{}, *filter{}, *browse{}, *previous{}, *next{}, *copy{}, *cancel{};
    GtkWidget *documentPanel{}, *graphPanel{}, *graphContent{}, *edgeEndpoints{}, *previousRead{}, *explore{};
    std::shared_ptr<const ArangoWorkspace> session;
    std::vector<ArangoWorkspace::Collection> collectionEntries;
    std::vector<ArangoWorkspace::Graph> graphEntries;
    ArangoWorkspace::Page preview;
    std::unique_ptr<GCancellable, decltype(&g_object_unref)> operation{nullptr, g_object_unref};
    std::optional<std::string> fieldUsed;
    std::string filterUsed;
    bool changing = false;
    unsigned page = 0;
    // AQL view (README, ArangoDB): editor, bind parameters, and the last result or plan.
    GtkWidget *views{}, *aqlPanel{}, *aqlEditor{}, *aqlParameters{}, *runAqlButton{}, *explainAqlButton{}, *profileAqlButton{};
    std::unique_ptr<EngineQueryLibrary> queries;
    GtkWidget *aqlSummary{}, *aqlRows{}, *aqlJson{}, *aqlCopy{}, *resultSplit{}, *planScroll{}, *planList{};
    bool aqlMode = false;
    ArangoWorkspace::AqlResult aqlResult;
    // Reviewed document edits (README, ArangoDB): staged on the browsed documents of a collection.
    std::unique_ptr<StagedDocumentEdits> edits;
    std::shared_ptr<ArangoDocumentEdits> documentEditor;

    static GtkWidget* caption(const std::string& text) {
        auto widget = gtk_label_new(text.c_str());
        gtk_label_set_xalign(GTK_LABEL(widget), 0);
        gtk_label_set_ellipsize(GTK_LABEL(widget), PANGO_ELLIPSIZE_END);
        return widget;
    }
    static void set(GtkWidget* label, const std::string& text) { gtk_label_set_text(GTK_LABEL(label), text.c_str()); }
    static std::string text(GtkWidget* entry) { return gtk_editable_get_text(GTK_EDITABLE(entry)); }
    static int selected(GtkWidget* list) {
        auto row = gtk_list_box_get_selected_row(GTK_LIST_BOX(list));
        return row ? gtk_list_box_row_get_index(row) : -1;
    }
    static GtkWidget* scroll(GtkWidget* view, int height) {
        auto widget = gtk_scrolled_window_new();
        gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(widget), height);
        gtk_widget_set_vexpand(widget, true);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(widget), view);
        return widget;
    }
    GtkWidget* button(GtkWidget* row, const char* title, GCallback action) {
        auto widget = gtk_button_new_with_label(title);
        gtk_box_append(GTK_BOX(row), widget);
        g_signal_connect_swapped(widget, "clicked", action, this);
        return widget;
    }
    static void clear(GtkWidget* list) {
        while (auto row = gtk_widget_get_first_child(list)) gtk_list_box_remove(GTK_LIST_BOX(list), row);
    }
    void showText(const std::string& value) const {
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(inspector)), value.c_str(), value.size());
    }

    void controls() const {
        const bool idle = !operation, live = session != nullptr, chosen = selected(collections) >= 0;
        const bool sameFilter = text(field) == fieldUsed && text(filter) == filterUsed;
        gtk_widget_set_sensitive(address, idle);
        gtk_button_set_label(GTK_BUTTON(connect), live ? "Switch connection" : "Connect");
        gtk_widget_set_sensitive(connect, idle && !text(address).empty());
        for (auto item : {disconnect, refresh, loadGraphs, collections, graphs})
            gtk_widget_set_sensitive(item, idle && live);
        for (auto item : {field, filter, browse}) gtk_widget_set_sensitive(item, idle && chosen);
        gtk_widget_set_sensitive(previous, idle && chosen && page > 0 && sameFilter);
        gtk_widget_set_sensitive(next, idle && chosen && preview.more && sameFilter);
        gtk_widget_set_visible(previousRead, chosen && fieldUsed.has_value() && !sameFilter);
        gtk_widget_set_sensitive(copy, idle && selected(documents) >= 0);
        gtk_widget_set_sensitive(edgeEndpoints, idle);
        gtk_widget_set_visible(cancel, !idle);
        const bool hasGraph = selected(graphs) >= 0;
        gtk_widget_set_visible(documentPanel, !aqlMode && !hasGraph);
        gtk_widget_set_visible(graphPanel, !aqlMode && hasGraph);
        if (explore) {
            gtk_widget_set_visible(explore, !aqlMode && hasGraph);
            gtk_widget_set_sensitive(explore, idle && session != nullptr);
        }
        gtk_widget_set_sensitive(graphPanel, idle);
        gtk_widget_set_visible(heading, !aqlMode);
        gtk_widget_set_visible(aqlPanel, aqlMode);
        const bool written = aqlText().find_first_not_of(" \t\r\n") != std::string::npos;
        for (auto item : {runAqlButton, explainAqlButton, profileAqlButton}) gtk_widget_set_sensitive(item, idle && live && written);
        for (auto item : {aqlEditor, aqlParameters}) gtk_widget_set_sensitive(item, idle && live);
        if (queries) queries->setSensitive(idle && live);
        gtk_widget_set_sensitive(aqlCopy, idle && selected(aqlRows) >= 0);
        gtk_widget_set_sensitive(views, live);
        if (edits) edits->refresh();
    }

    // The engine for staged document edits, bound to the session open now.
    std::optional<StagedDocumentEdits::Engine> editEngine() const {
        if (!session || !documentEditor) return std::nullopt;
        StagedDocumentEdits::Engine engine;
        const auto editor = documentEditor;
        engine.name = "ArangoDB";
        engine.inspect = [editor](const std::string& name, GCancellable* cancel) { return editor->inspect(name, cancel); };
        engine.snapshot = [editor](const DocumentEdits::Collection& collection, DocumentEdits::Kind kind, const std::string& key, GCancellable* cancel) {
            return editor->snapshot(collection, kind, key, cancel);
        };
        engine.newDocument = [](const DocumentEdits::Collection& collection) { return ArangoDocumentEdits::newDocument(collection); };
        engine.check = [editor](const DocumentEdits::Collection& collection, const std::optional<DocumentEdits::Change>& original, const std::string& text) {
            return editor->check(collection, original, text);
        };
        engine.plan = [editor](const DocumentEdits::Change& change) { return editor->plan(change); };
        engine.nonAtomic = [](GCancellable* cancel) { return ArangoDocumentEdits::nonAtomic(cancel); };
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
        struct Pending { ArangoView* view; std::function<void()> next; };
        g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, +[](gpointer data) -> gboolean {
            auto pending = static_cast<Pending*>(data);
            if (pending->view->operation) return G_SOURCE_CONTINUE;
            pending->next();
            return G_SOURCE_REMOVE;
        }, new Pending{this, std::move(next)}, +[](gpointer data) { delete static_cast<Pending*>(data); });
    }

    std::string aqlText() const {
        if (!aqlEditor) return {};
        GtkTextIter start, end;
        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(aqlEditor));
        gtk_text_buffer_get_bounds(buffer, &start, &end);
        std::unique_ptr<char, decltype(&g_free)> value(gtk_text_buffer_get_text(buffer, &start, &end, false), g_free);
        return value.get();
    }

    void setAqlText(const std::string& value) {
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(aqlEditor)), value.c_str(), static_cast<int>(value.size()));
    }

    void announceAql() {
        if (session) announceObject({session->name(), "AQL query", "Read-only", std::to_string(collectionEntries.size()) + " collections"});
    }

    void setMode(bool query) {
        if (query && edits) edits->reset();
        aqlMode = query;
        selectSegment(views, query ? 1 : 0);
        if (query) announceAql();
        else if (const auto index = selected(collections); index >= 0 && session) {
            const auto& entry = collectionEntries.at(index);
            announceObject({session->name(), entry.name, entry.edge ? "Edge collection" : "Collection",
                std::to_string(preview.documents.size()) + " documents · page " + std::to_string(page + 1)});
        } else announceObject({});
        controls();
        if (query) gtk_widget_grab_focus(aqlEditor);
    }

    void showAqlRow() {
        const auto index = selected(aqlRows);
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(aqlJson)),
            index >= 0 && static_cast<size_t>(index) < aqlResult.rows.size() ? aqlResult.rows[index].json.c_str() : "", -1);
        controls();
    }

    void showPlan(const ArangoWorkspace::AqlPlan& plan) {
        while (auto child = gtk_widget_get_first_child(planList)) gtk_box_remove(GTK_BOX(planList), child);
        std::vector<PlanStep> steps;
        for (const auto& step : plan.steps) steps.push_back({step.depth, step.label, step.detail, step.items, step.cost, step.fullScan, ""});
        auto join = [](const std::vector<std::string>& items) {
            std::string text;
            for (const auto& item : items) text += (text.empty() ? "" : ", ") + item;
            return text;
        };
        std::unique_ptr<char, decltype(&g_free)> total(g_strdup_printf("Estimated cost %.1f", plan.cost), g_free);
        std::vector<std::string> facts{total.get(), plan.indexes.empty() ? "No index is used." : "Indexes used: " + join(plan.indexes),
                                       plan.rules.empty() ? "No optimizer rules applied." : "Optimizer rules: " + join(plan.rules)};
        for (const auto& warning : plan.warnings) facts.push_back("Warning: " + warning);
        gtk_box_append(GTK_BOX(planList), PlanSteps::widget(steps, facts, "items"));
        gtk_widget_set_visible(resultSplit, false);
        gtk_widget_set_visible(planScroll, true);
    }

    // Profile (README, ArangoDB queries): the query runs read-only with profiling, and the plan shows each step's own
    // time, rows out against the estimate, and calls.
    void profileAql() {
        if (!session) return;
        const auto query = aqlText(), parameters = text(aqlParameters);
        auto profile = std::make_shared<ArangoQueries::Profile>();
        work("Profiling the AQL query…", [profile, current = session, query, parameters](GCancellable* cancel) {
            *profile = current->profileAql(query, parameters, cancel);
        }, [this, profile] {
            while (auto child = gtk_widget_get_first_child(planList)) gtk_box_remove(GTK_BOX(planList), child);
            std::vector<PlanStep> steps;
            const ArangoQueries::ProfiledStep* slowest = nullptr;
            for (const auto& step : profile->steps) {
                steps.push_back({step.depth, step.label, step.detail, step.calls == 0 ? std::nullopt : std::optional<double>(static_cast<double>(step.items)),
                    step.cost, step.fullScan, ArangoQueries::stepNote(step)});
                if (!slowest || step.seconds > slowest->seconds) slowest = &step;
            }
            gtk_box_append(GTK_BOX(planList), PlanSteps::widget(steps, ArangoQueries::summary(*profile), "out"));
            gtk_widget_set_visible(resultSplit, false);
            gtk_widget_set_visible(planScroll, true);
            std::string label = slowest ? slowest->label : "";
            for (auto& ch : label) ch = static_cast<char>(g_ascii_tolower(ch));
            set(aqlSummary, "Profiled in " + Figures::format("%.2f", profile->seconds * 1000) + " ms · " + std::to_string(profile->rows) + " rows" +
                (profile->more ? " and more" : "") + (slowest && slowest->seconds > 0 ? " · most time in " + label + " (" + Figures::format("%.0f", slowest->share * 100) + "%)" : ""));
            set(notice, "Profile ready.");
        });
    }

    void runAql(bool explain) {
        if (!session) return;
        const auto query = aqlText(), parameters = text(aqlParameters);
        if (explain) {
            auto plan = std::make_shared<ArangoWorkspace::AqlPlan>();
            work("Explaining the AQL query…", [plan, current = session, query, parameters](GCancellable* cancel) {
                *plan = current->explainAql(query, parameters, cancel);
            }, [this, plan] {
                showPlan(*plan);
                std::unique_ptr<char, decltype(&g_free)> summary(g_strdup_printf("Plan with %zu steps · estimated cost %.1f%s",
                    plan->steps.size(), plan->cost,
                    std::ranges::any_of(plan->steps, &ArangoWorkspace::AqlStep::fullScan) ? " · includes a full collection scan" : ""), g_free);
                set(aqlSummary, summary.get());
                set(notice, "Plan ready.");
            });
            return;
        }
        auto result = std::make_shared<ArangoWorkspace::AqlResult>();
        const auto started = g_get_monotonic_time();
        work("Running the AQL query…", [result, current = session, query, parameters](GCancellable* cancel) {
            *result = current->runAql(query, parameters, cancel);
        }, [this, result, query, parameters, started] {
            aqlResult = std::move(*result);
            clear(aqlRows);
            for (const auto& row : aqlResult.rows) gtk_list_box_append(GTK_LIST_BOX(aqlRows), caption(row.title));
            gtk_widget_set_visible(resultSplit, true);
            gtk_widget_set_visible(planScroll, false);
            if (!aqlResult.rows.empty())
                gtk_list_box_select_row(GTK_LIST_BOX(aqlRows), gtk_list_box_get_row_at_index(GTK_LIST_BOX(aqlRows), 0));
            else showAqlRow();
            const auto scanned = aqlResult.scannedFull + aqlResult.scannedIndex;
            std::unique_ptr<char, decltype(&g_free)> timing(g_strdup_printf("%.1f", aqlResult.seconds * 1000), g_free);
            std::string summary = (aqlResult.rows.empty() ? "No results" : std::to_string(aqlResult.rows.size()) + " results") +
                (aqlResult.more ? " · showing the first " + std::to_string(ArangoWorkspace::aqlRowLimit) : "") +
                " · " + timing.get() + " ms on the server · " + std::to_string(scanned) + " documents scanned" +
                (aqlResult.scannedFull > 0 ? " (" + std::to_string(aqlResult.scannedFull) + " by full scan)" : "");
            for (const auto& warning : aqlResult.warnings) summary += " · Warning: " + warning;
            set(aqlSummary, summary);
            set(notice, "Query finished.");
            if (queries) queries->record(query, parameters, aqlResult.rows.size(), (g_get_monotonic_time() - started) / 1000);
        });
    }


    void work(const char* message, std::function<void(GCancellable*)> perform, std::function<void()> show) {
        if (operation) return;
        operation.reset(g_cancellable_new());
        controls();
        set(notice, message);
        g_application_hold(app);
        auto task = g_task_new(pageRoot, operation.get(), +[](GObject*, GAsyncResult* output, gpointer context) {
            auto view = static_cast<ArangoView*>(context);
            const auto work = static_cast<Work*>(g_task_get_task_data(G_TASK(output)));
            const bool visible = view->pageShown;
            if (visible) {
                if (g_cancellable_is_cancelled(view->operation.get())) set(view->notice, "ArangoDB operation stopped.");
                else if (!work->error.empty()) set(view->notice, work->error);
                else work->show();
            }
            view->operation.reset();
            if (visible) view->controls();
            g_application_release(view->app);
        }, this);
        g_task_set_task_data(task, new Work{std::move(perform), std::move(show), {}}, +[](gpointer data) {
            delete static_cast<Work*>(data);
        });
        g_task_run_in_thread(task, +[](GTask* task, gpointer, gpointer data, GCancellable* cancel) {
            auto work = static_cast<Work*>(data);
            try { if (!g_cancellable_is_cancelled(cancel)) work->perform(cancel); }
            catch (const std::exception& error) { work->error = error.what(); }
            g_task_return_boolean(task, true);
        });
        g_object_unref(task);
    }

    void showDocuments(ArangoWorkspace::Page data) {
        clear(documents);
        preview = std::move(data);
        showText("");
        for (const auto& item : preview.documents) gtk_list_box_append(GTK_LIST_BOX(documents), caption(item.name));
        if (!preview.documents.empty())
            gtk_list_box_select_row(GTK_LIST_BOX(documents), gtk_list_box_get_row_at_index(GTK_LIST_BOX(documents), 0));
        else showSelectedDocument();
    }

    void clearPreview() {
        page = 0;
        fieldUsed.reset();
        set(heading, "Documents");
        showDocuments({});
        announceObject({});
    }

    void showCollections(std::vector<ArangoWorkspace::Collection> data) {
        changing = true;
        clear(collections);
        collectionEntries = std::move(data);
        if (queries) {
            queries->catalog.clear();
            for (const auto& item : collectionEntries) queries->catalog.push_back({item.name, item.name, item.edge ? "Edge collection" : "Collection"});
        }
        for (const auto& item : collectionEntries)
            gtk_list_box_append(GTK_LIST_BOX(collections), caption(item.name + (item.edge ? " · Edges" : " · Documents")));
        changing = false;
        clearPreview();
        set(notice, std::to_string(collectionEntries.size()) + " collections");
        graph();
    }

    void open() {
        if (operation || (edits && edits->blocksSwitch())) return;
        struct Connected { std::shared_ptr<const ArangoWorkspace> session; std::vector<ArangoWorkspace::Collection> entries; };
        auto result = std::make_shared<Connected>();
        const auto endpoint = text(address);
        work("Opening ArangoDB…", [result, endpoint](GCancellable* cancel) {
            result->session = std::make_shared<const ArangoWorkspace>(endpoint);
            result->entries = result->session->collections(cancel);
        }, [this, result, endpoint] {
            session = std::move(result->session);
            documentEditor = std::make_shared<ArangoDocumentEdits>(session);
            if (edits) edits->reset();
            gtk_editable_set_text(GTK_EDITABLE(address), "");
            set(identity, session->name());
            clear(graphs);
            graphEntries.clear();
            showCollections(std::move(result->entries));
            if (aqlText().empty()) {
                const auto starter = std::ranges::find(collectionEntries, false, &ArangoWorkspace::Collection::edge);
                if (starter != collectionEntries.end())
                    setAqlText("FOR doc IN " + starter->name + "\n  SORT doc._key\n  LIMIT 20\n  RETURN doc");
            }
            if (queries) queries->connect(session->name());
            announceConnected(endpoint, session->name());
            if (aqlMode) announceAql();
        });
    }

    void presentPage(ArangoWorkspace::Page result, const ArangoWorkspace::Collection& entry, unsigned target,
                     const std::string& attribute, const std::string& value) {
        fieldUsed = attribute;
        filterUsed = value;
        page = target;
        showDocuments(std::move(result));
        set(heading, entry.name + (entry.edge ? " · Edges" : " · Documents") + " · Page " + std::to_string(page + 1));
        if (session) announceObject({session->name(), entry.name, entry.edge ? "Edge collection" : "Collection",
            std::to_string(preview.documents.size()) + " documents · page " + std::to_string(page + 1)});
        set(notice, std::to_string(preview.documents.size()) + " documents on this page" +
            (preview.more ? " · More documents available" : ""));
    }

    void read(unsigned target) {
        if (!session || selected(collections) < 0) return;
        auto result = std::make_shared<ArangoWorkspace::Page>();
        auto entry = collectionEntries.at(selected(collections));
        auto attribute = text(field), value = text(filter);
        work("Reading documents…", [result, current = session, entry, attribute, value, target](GCancellable* cancel) {
            *result = current->browse(entry, target, attribute, value, cancel);
        }, [this, result, entry, target, attribute, value] {
            presentPage(std::move(*result), entry, target, attribute, value);
        });
    }

    GtkListBoxRow* collectionRow(const std::string_view name) const {
        const auto found = std::ranges::find(collectionEntries, name, &ArangoWorkspace::Collection::name);
        return found == collectionEntries.end() ? nullptr :
            gtk_list_box_get_row_at_index(GTK_LIST_BOX(collections), std::distance(collectionEntries.begin(), found));
    }

    void selectCollection(GtkListBoxRow* row, const char* attribute, const std::string& value) {
        if (edits && gtk_list_box_get_selected_row(GTK_LIST_BOX(collections)) != row) edits->reset();
        changing = true;
        gtk_list_box_unselect_all(GTK_LIST_BOX(graphs));
        gtk_list_box_select_row(GTK_LIST_BOX(collections), row);
        changing = false;
        gtk_editable_set_text(GTK_EDITABLE(field), attribute);
        gtk_editable_set_text(GTK_EDITABLE(filter), value.c_str());
    }

    void openCollection(GtkListBoxRow* row) {
        if (changing || operation) return;
        if (row && aqlMode) setMode(false);
        if (!row) {
            if (edits) edits->reset();
            clearPreview();
            controls();
            return;
        }
        selectCollection(row, "", "");
        clearPreview();
        read(0);
    }

    void followEdge(const ArangoWorkspace::EdgeEndpoint& endpoint) {
        const auto target = std::ranges::find(collectionEntries, endpoint.collection, &ArangoWorkspace::Collection::name);
        if (!session || target == collectionEntries.end()) return;
        auto result = std::make_shared<ArangoWorkspace::Page>();
        const auto value = endpoint.filterValue();
        work("Opening ArangoDB document…", [result, current = session, entry = *target, value](GCancellable* cancel) {
            *result = current->browse(entry, 0, "_id", value, cancel);
        }, [this, result, entry = *target, identifier = endpoint.identifier, value] {
            if (result->documents.empty()) {
                set(notice, "Document " + identifier + " is unavailable. The edge is still open.");
                return;
            }
            selectCollection(collectionRow(entry.name), "_id", value);
            presentPage(std::move(*result), entry, 0, "_id", value);
        });
    }

    void showSelectedDocument() {
        while (auto child = gtk_widget_get_first_child(edgeEndpoints)) gtk_box_remove(GTK_BOX(edgeEndpoints), child);
        const auto index = selected(documents);
        if (index < 0 || static_cast<size_t>(index) >= preview.documents.size()) {
            showText("");
            gtk_widget_set_visible(edgeEndpoints, false);
            controls();
            return;
        }
        const auto& document = preview.documents[index];
        showText(document.json);
        const auto add = [this](const char* role, const std::optional<ArangoWorkspace::EdgeEndpoint>& target) {
            if (!target) return;
            auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
            gtk_box_append(GTK_BOX(row), caption(role));
            auto link = gtk_button_new_with_label(target->identifier.c_str());
            gtk_widget_add_css_class(link, "flat");
            const auto accessName = std::string(role) + ", " + target->identifier;
            gtk_accessible_update_property(GTK_ACCESSIBLE(link), GTK_ACCESSIBLE_PROPERTY_LABEL, accessName.c_str(), -1);
            const bool available = collectionRow(target->collection) != nullptr;
            gtk_widget_set_sensitive(link, available);
            gtk_widget_set_tooltip_text(link, available ? "Open document" : "Collection unavailable on this connection.");
            g_object_set_data_full(G_OBJECT(link), "edge-endpoint", new ArangoWorkspace::EdgeEndpoint(*target),
                +[](gpointer data) { delete static_cast<ArangoWorkspace::EdgeEndpoint*>(data); });
            g_signal_connect(link, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                auto view = static_cast<ArangoView*>(data);
                const auto endpoint = static_cast<const ArangoWorkspace::EdgeEndpoint*>(g_object_get_data(G_OBJECT(button), "edge-endpoint"));
                view->followEdge(*endpoint);
            }), this);
            gtk_box_append(GTK_BOX(row), link);
            gtk_box_append(GTK_BOX(edgeEndpoints), row);
        };
        add("From", document.from);
        add("To", document.to);
        gtk_widget_set_visible(edgeEndpoints, document.from || document.to);
        controls();
    }

    void graphCollections(GtkWidget* section, const std::string& role, const std::vector<std::string>& names) {
        gtk_box_append(GTK_BOX(section), caption(role));
        for (const auto& name : names) {
            auto link = gtk_button_new_with_label(name.c_str());
            gtk_widget_set_halign(link, GTK_ALIGN_START);
            gtk_widget_add_css_class(link, "flat");
            g_object_set_data_full(G_OBJECT(link), "arango-collection", g_strdup(name.c_str()), g_free);
            const auto accessName = role + ", " + name;
            gtk_accessible_update_property(GTK_ACCESSIBLE(link), GTK_ACCESSIBLE_PROPERTY_LABEL, accessName.c_str(), -1);
            const bool available = collectionRow(name) != nullptr;
            gtk_widget_set_sensitive(link, available);
            gtk_widget_set_tooltip_text(link, available ? "Browse collection" : "Collection unavailable on this connection.");
            g_signal_connect(link, "clicked", G_CALLBACK(+[](GtkButton* source, gpointer data) {
                auto view = static_cast<ArangoView*>(data);
                if (view->operation) return;
                const auto name = static_cast<const char*>(g_object_get_data(G_OBJECT(source), "arango-collection"));
                view->openCollection(view->collectionRow(name));
            }), this);
            gtk_box_append(GTK_BOX(section), link);
        }
    }

    // The graph explorer (README, ArangoDB graph): a window with a start document, depth, direction and an optional
    // path target; a click on a document draws its neighbours.
    struct Exploration {
        ArangoGraph graph;
        bool fresh = true;
        std::string from;
        std::vector<std::string> firstCollections;
        GtkWidget *start{}, *depth{}, *direction{}, *target{};
    };

    void exploreGraph() {
        const auto index = selected(graphs);
        if (!session || index < 0) return;
        const auto& chosen = graphEntries.at(static_cast<size_t>(index));
        auto exploration = std::make_shared<Exploration>();
        exploration->graph.graph = chosen.name;
        for (const auto& edge : chosen.edges) for (const auto& name : edge.from) exploration->firstCollections.push_back(name);
        for (const auto& name : chosen.orphanCollections) exploration->firstCollections.push_back(name);
        auto tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        auto entry = [&](const char* placeholder, const char* name) {
            auto widget = gtk_entry_new();
            gtk_entry_set_placeholder_text(GTK_ENTRY(widget), placeholder);
            gtk_accessible_update_property(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1);
            gtk_widget_set_hexpand(widget, true);
            gtk_box_append(GTK_BOX(tools), widget);
            return widget;
        };
        exploration->start = entry("Start document, e.g. collection/key", "Start document");
        static const char* depths[] = {"1 step", "2 steps", "3 steps", nullptr};
        static const char* ways[] = {"Any direction", "Outbound", "Inbound", nullptr};
        exploration->depth = gtk_drop_down_new_from_strings(depths);
        exploration->direction = gtk_drop_down_new_from_strings(ways);
        gtk_box_append(GTK_BOX(tools), exploration->depth);
        gtk_box_append(GTK_BOX(tools), exploration->direction);
        exploration->target = entry("Shortest path to (optional)", "Shortest path to");
        auto draw = gtk_button_new_with_label("Draw");
        gtk_widget_add_css_class(draw, "suggested-action");
        gtk_box_append(GTK_BOX(tools), draw);
        auto read = [](const std::shared_ptr<Exploration>& state) {
            // Runs on the worker thread; the main thread set the request before the read started.
            const auto& graph = state->graph;
            std::pair<std::string, std::string> request;
            if (state->fresh && !graph.target.empty()) request = ArangoGraph::shortestPath(graph.graph, state->from, graph.target);
            else request = ArangoGraph::traversal(graph.graph, state->from, state->fresh ? graph.depth : 1, state->fresh ? graph.direction : "ANY");
            return request;
        };
        auto state = InsightWindow::open(window, "ArangoDB graph", chosen.name + " · explore from a document",
            [current = session, exploration, read](GCancellable* cancel) {
                std::lock_guard guard(exploration->graph.lock);
                auto& graph = exploration->graph;
                if (exploration->fresh && exploration->from.empty()) {
                    // Start from the first document of the graph's first vertex collection.
                    for (const auto& name : exploration->firstCollections) {
                        const auto first = current->runAql("FOR d IN @@source LIMIT 1 RETURN d._id", "{\"@source\": \"" + name + "\"}", cancel);
                        if (!first.rows.empty()) { exploration->from = first.rows[0].json; break; }
                    }
                    if (exploration->from.size() > 1 && exploration->from.front() == '"') exploration->from = exploration->from.substr(1, exploration->from.size() - 2);
                    graph.start = exploration->from;
                }
                const auto [query, parameters] = read(exploration);
                const auto result = current->runAql(query, parameters, cancel);
                if (exploration->fresh) graph.clear();
                for (const auto& row : result.rows) graph.merge(row.json, exploration->fresh);
                if (!exploration->fresh) graph.select(exploration->from);
                return graph.report();
            },
            [exploration](const std::shared_ptr<InsightWindow::State>& window, const std::string& id) {
                if (window->pending) return;
                exploration->fresh = false;
                exploration->from = id;
                InsightWindow::read(window);
            }, tools, 470);
        auto held = new std::weak_ptr<InsightWindow::State>(state);
        g_object_set_data_full(G_OBJECT(draw), "insight", held, +[](gpointer data) { delete static_cast<std::weak_ptr<InsightWindow::State>*>(data); });
        g_object_set_data(G_OBJECT(draw), "exploration", exploration.get());
        g_signal_connect(draw, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer) {
            auto window = static_cast<std::weak_ptr<InsightWindow::State>*>(g_object_get_data(G_OBJECT(button), "insight"))->lock();
            auto exploration = static_cast<Exploration*>(g_object_get_data(G_OBJECT(button), "exploration"));
            if (!window || window->pending) return;
            auto& graph = exploration->graph;
            graph.start = gtk_editable_get_text(GTK_EDITABLE(exploration->start));
            graph.depth = static_cast<int>(gtk_drop_down_get_selected(GTK_DROP_DOWN(exploration->depth))) + 1;
            graph.direction = ArangoGraph::directions[std::min<guint>(gtk_drop_down_get_selected(GTK_DROP_DOWN(exploration->direction)), 2)];
            graph.target = gtk_editable_get_text(GTK_EDITABLE(exploration->target));
            exploration->fresh = true;
            exploration->from = graph.start;
            InsightWindow::read(window);
        }), nullptr);
    }

    void graph() {
        if (changing) return;
        while (auto child = gtk_widget_get_first_child(graphContent)) gtk_box_remove(GTK_BOX(graphContent), child);
        if (selected(graphs) < 0) {
            if (selected(collections) < 0) set(heading, "Documents");
            controls();
            return;
        }
        changing = true;
        gtk_list_box_unselect_all(GTK_LIST_BOX(collections));
        changing = false;
        if (aqlMode) setMode(false);
        clearPreview();
        const auto& chosen = graphEntries.at(selected(graphs));
        for (const auto& edge : chosen.edges) {
            auto section = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
            graphCollections(section, "Edge collection", {edge.collection});
            graphCollections(section, "From", edge.from);
            graphCollections(section, "To", edge.to);
            gtk_box_append(GTK_BOX(graphContent), section);
        }
        if (!chosen.orphanCollections.empty()) graphCollections(graphContent, "Orphan vertex collections", chosen.orphanCollections);
        if (chosen.edges.empty() && chosen.orphanCollections.empty())
            gtk_box_append(GTK_BOX(graphContent), caption("No collections are declared for this graph."));
        set(heading, chosen.name + " · Named graph");
        if (session) announceObject({session->name(), chosen.name, "Graph", ""});
        controls();
    }

public:
    bool verifyGraphNavigation() {
        showCollections({{"depots", false}, {"routes", true}, {"shipments", false}});
        graphEntries = {{"registry", {{"routes", {"shipments"}, {"warehouses"}}}, {"depots"}}};
        gtk_list_box_append(GTK_LIST_BOX(graphs), caption("registry"));
        gtk_list_box_select_row(GTK_LIST_BOX(graphs), gtk_list_box_get_row_at_index(GTK_LIST_BOX(graphs), 0));
        const auto edge = gtk_widget_get_first_child(graphContent);
        const auto orphan = gtk_widget_get_last_child(graphContent);
        if (!GTK_IS_BOX(edge) || !GTK_IS_BUTTON(orphan) || !gtk_widget_get_visible(graphPanel) ||
            gtk_widget_get_visible(documentPanel) || std::string_view(gtk_button_get_label(GTK_BUTTON(orphan))) != "depots")
            return false;
        const auto destination = gtk_widget_get_last_child(edge);
        if (!GTK_IS_BUTTON(destination) || gtk_widget_get_sensitive(destination)) return false;
        g_signal_emit_by_name(orphan, "clicked");
        if (selected(collections) != 0 || selected(graphs) >= 0 ||
            !gtk_widget_get_visible(documentPanel) || gtk_widget_get_visible(graphPanel)) return false;
        openCollection(collectionRow("routes"));
        showDocuments({{{"audit", "{}", ArangoWorkspace::EdgeEndpoint{"shipments", "shipments/001"},
            ArangoWorkspace::EdgeEndpoint{"warehouses", "warehouses/western"}}}});
        const auto from = gtk_widget_get_last_child(gtk_widget_get_first_child(edgeEndpoints));
        const auto to = gtk_widget_get_last_child(gtk_widget_get_last_child(edgeEndpoints));
        if (!GTK_IS_BUTTON(from) || !gtk_widget_get_sensitive(from) || !GTK_IS_BUTTON(to) || gtk_widget_get_sensitive(to)) return false;
        g_signal_emit_by_name(from, "clicked");
        return selected(collections) == 1 && text(field).empty() && gtk_widget_get_visible(edgeEndpoints);
    }

    bool verifyRejectedSwitch(const auto& awaitOperation) {
        auto current = std::make_shared<const ArangoWorkspace>("http://cowboy@127.0.0.1/fixture");
        session = current;
        gtk_list_box_select_row(GTK_LIST_BOX(graphs), gtk_list_box_get_row_at_index(GTK_LIST_BOX(graphs), 0));
        gtk_editable_set_text(GTK_EDITABLE(address), "http://127.0.0.1:0/");
        if (!gtk_widget_get_sensitive(connect) || g_strcmp0(gtk_button_get_label(GTK_BUTTON(connect)), "Switch connection") != 0)
            return false;
        gtk_window_set_focus(window, nullptr);
        open();
        if (!awaitOperation([this] { return operation != nullptr; })) return false;
        const bool retained = session == current &&
            selected(graphs) == 0 && graphEntries.size() == 1 && graphEntries.front().name == "registry" &&
            gtk_widget_get_visible(graphPanel) &&
            g_str_has_prefix(gtk_label_get_text(GTK_LABEL(notice)), "Enter a valid ArangoDB");
        g_signal_emit_by_name(disconnect, "clicked");
        return retained;
    }

    bool verifyLiveEdge(const auto& awaitOperation, const char* fixture) {
        if (!g_regex_match_simple(R"(\Ahttp://cowboy_reader:cowboy-arango-fixture@127\.0\.0\.1:[0-9]+/cowboy_arango_fixture\z)",
                                  fixture, G_REGEX_DEFAULT, G_REGEX_MATCH_DEFAULT)) return false;
        const auto wait = [&] { return awaitOperation([this] { return operation != nullptr; }); };
        const auto edgeButton = [this] {
            auto row = gtk_widget_get_last_child(edgeEndpoints);
            return row ? gtk_widget_get_last_child(row) : nullptr;
        };
        gtk_editable_set_text(GTK_EDITABLE(address), fixture);
        g_signal_emit_by_name(connect, "clicked");
        if (!wait() || !session) return false;
        auto routes = collectionRow("routes");
        if (!routes) return false;
        gtk_list_box_select_row(GTK_LIST_BOX(collections), routes);
        if (!wait() || preview.documents.size() != 2) return false;
        const auto missing = std::ranges::find_if(preview.documents, [](const auto& document) {
            return document.to && document.to->identifier == "warehouses/missing";
        });
        if (missing == preview.documents.end()) return false;
        auto list = GTK_LIST_BOX(documents);
        gtk_list_box_select_row(list, gtk_list_box_get_row_at_index(list, std::distance(preview.documents.begin(), missing)));
        auto destination = edgeButton();
        if (!GTK_IS_BUTTON(destination) || !gtk_widget_get_sensitive(destination)) return false;
        g_signal_emit_by_name(destination, "clicked");
        if (!wait() || gtk_list_box_get_selected_row(GTK_LIST_BOX(collections)) != routes ||
            !text(field).empty() || preview.documents.size() != 2 || edgeButton() != destination ||
            g_strcmp0(gtk_label_get_text(GTK_LABEL(notice)), "Document warehouses/missing is unavailable. The edge is still open.") != 0)
            return false;
        const auto available = std::ranges::find_if(preview.documents, [](const auto& document) {
            return document.to && document.to->identifier == "warehouses/western";
        });
        if (available == preview.documents.end()) return false;
        gtk_list_box_select_row(list, gtk_list_box_get_row_at_index(list, std::distance(preview.documents.begin(), available)));
        destination = edgeButton();
        if (!GTK_IS_BUTTON(destination) || !gtk_widget_get_sensitive(destination)) return false;
        g_signal_emit_by_name(destination, "clicked");
        if (!wait() || preview.documents.size() != 1 || preview.documents.front().name != "western" ||
            text(field) != "_id" || text(filter) != R"("warehouses/western")") return false;

        const auto click = [&](GtkWidget* button) {
            if (!gtk_widget_is_sensitive(button)) return false;
            g_signal_emit_by_name(button, "clicked");
            return wait();
        };
        gtk_list_box_select_row(GTK_LIST_BOX(collections), collectionRow("shipments"));
        if (!wait() || preview.documents.size() != 50 || !click(next) || page != 1) return false;
        // Document edits: off on the open collection, on and off again without staging anything (README, ArangoDB).
        if (!edits->verifyToggle(wait, "shipments", [this] { return std::string(gtk_label_get_text(GTK_LABEL(notice))); })) {
            g_printerr("ArangoDB document edit toggle regression.\n");
            return false;
        }
        const auto secondPage = [this] {
            return preview.documents.size() == 3 && preview.documents.front().name == "051" && preview.documents.back().name == "053";
        };
        gtk_editable_set_text(GTK_EDITABLE(field), "state");
        gtk_editable_set_text(GTK_EDITABLE(filter), "[");
        if (!gtk_widget_get_visible(previousRead) || gtk_widget_is_sensitive(previous) || gtk_widget_is_sensitive(next) ||
            !click(browse) || !secondPage() || !gtk_widget_get_visible(previousRead) ||
            !g_str_has_prefix(gtk_label_get_text(GTK_LABEL(notice)), "Check the JSON value")) return false;
        gtk_editable_set_text(GTK_EDITABLE(filter), R"("received")");
        if (!click(browse) || page != 0 || gtk_widget_get_visible(previousRead) ||
            preview.documents.size() != 1 || preview.documents.front().name != "001") return false;
        gtk_editable_set_text(GTK_EDITABLE(filter), R"("unknown")");
        if (!click(browse) || !preview.documents.empty() || gtk_widget_get_visible(previousRead)) return false;
        gtk_editable_set_text(GTK_EDITABLE(filter), R"("received")");
        const bool emptyMarked = gtk_widget_get_visible(previousRead);

        // AQL view: a query with a bind parameter, a refused write, and the plan.
        g_signal_emit_by_name(gtk_widget_get_last_child(views), "clicked");
        if (!aqlMode || !gtk_widget_get_visible(aqlPanel) || gtk_widget_get_visible(documentPanel)) return false;
        setAqlText("FOR s IN shipments FILTER s.state == @state RETURN s._key");
        gtk_editable_set_text(GTK_EDITABLE(aqlParameters), R"({"state": "received"})");
        if (!click(runAqlButton) || aqlResult.rows.size() != 1 || aqlResult.rows.front().title != "001" ||
            !queries || queries->recent().empty() || queries->recent().front().text != aqlText()) return false;
        setAqlText("FOR s IN shipments REMOVE s IN shipments");
        if (!click(runAqlButton) || !g_str_has_prefix(gtk_label_get_text(GTK_LABEL(notice)), "This query changes data.") ||
            aqlResult.rows.size() != 1) return false;
        setAqlText("FOR s IN shipments FILTER s.state == 'received' RETURN s");
        gtk_editable_set_text(GTK_EDITABLE(aqlParameters), "");
        if (!click(explainAqlButton) || !gtk_widget_get_visible(planScroll) ||
            !g_str_has_suffix(gtk_label_get_text(GTK_LABEL(aqlSummary)), "includes a full collection scan")) return false;
        if (!click(profileAqlButton) || !gtk_widget_get_visible(planScroll) ||
            !g_str_has_prefix(gtk_label_get_text(GTK_LABEL(aqlSummary)), "Profiled in ")) return false;
        g_signal_emit_by_name(gtk_widget_get_first_child(views), "clicked");
        if (aqlMode || !gtk_widget_get_visible(documentPanel)) return false;
        g_signal_emit_by_name(disconnect, "clicked");
        return emptyMarked && !gtk_widget_get_visible(previousRead);
    }

    ArangoView(GtkWindow* window, GApplication* app, EngineConnectionLibrary* library = nullptr)
        : EnginePage(library), window(window), app(app) {}

    // Leaving the page keeps the session, as closing the old window did; a running read is stopped first.
    bool requestClose() {
        if (!operation) {
            gtk_editable_set_text(GTK_EDITABLE(address), "");
            return true;
        }
        g_cancellable_cancel(operation.get());
        return false;
    }

    void connectAddress(const std::string& value) {
        if (operation) return;
        gtk_editable_set_text(GTK_EDITABLE(address), value.c_str());
        open();
    }

    void show() {
        // Connection controls; the shell shows them from the sidebar's connection menu.
        identity = caption("Disconnected");
        auto connection = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        address = gtk_password_entry_new();
        g_object_set(address, "placeholder-text", "http://user@localhost:8529/warehouse", nullptr);
        gtk_widget_set_hexpand(address, true);
        gtk_box_append(GTK_BOX(connection), address);
        connect = button(connection, "Connect", G_CALLBACK(+[](ArangoView* view) { view->open(); }));
        gtk_widget_add_css_class(connect, "suggested-action");
        disconnect = button(connection, "Disconnect", G_CALLBACK(+[](ArangoView* view) {
            if (view->edits && view->edits->blocksSwitch()) return;
            view->session.reset();
            view->documentEditor.reset();
            if (view->edits) view->edits->reset();
            gtk_editable_set_text(GTK_EDITABLE(view->address), "");
            clear(view->graphs);
            view->graphEntries.clear();
            view->showCollections({});
            set(view->identity, "Disconnected");
            set(view->notice, "Enter an ArangoDB connection URI.");
            view->aqlResult = {};
            clear(view->aqlRows);
            view->showAqlRow();
            if (view->queries) view->queries->connect("");
            view->aqlMode = false;
            selectSegment(view->views, 0);
            view->announceDisconnected();
            view->controls();
        }));
        cancel = button(connection, "Cancel", G_CALLBACK(+[](ArangoView* view) { g_cancellable_cancel(view->operation.get()); }));
        cancelButton = cancel;
        auto area = connectionArea(identity, connection);
        attachSavedConnections("arango", {ArangoWorkspace::splitPassword, ArangoWorkspace::withPassword, ArangoWorkspace::signsIn},
            [this](const std::string& value) { connectAddress(value); },
            [this] { return text(address); }, connection);
        notice = caption("Enter an ArangoDB connection URI.");
        gtk_label_set_ellipsize(GTK_LABEL(notice), PANGO_ELLIPSIZE_NONE);
        gtk_label_set_wrap(GTK_LABEL(notice), true);
        gtk_box_append(GTK_BOX(area), notice);
        adoptNotice(notice);

        // Sidebar: collections, then named graphs.
        auto explorer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_add_css_class(explorer, "sidebar-objects");
        gtk_box_append(GTK_BOX(explorer), capsLabel("Collections"));
        collections = gtk_list_box_new();
        gtk_widget_add_css_class(collections, "object-list");
        gtk_box_append(GTK_BOX(explorer), scroll(collections, 125));
        refresh = button(explorer, "Refresh collections", G_CALLBACK(+[](ArangoView* view) {
            if (!view->session) return;
            auto result = std::make_shared<std::vector<ArangoWorkspace::Collection>>();
            view->work("Refreshing collections…", [result, session = view->session](GCancellable* cancel) {
                *result = session->collections(cancel);
            }, [view, result] { view->showCollections(std::move(*result)); });
        }));
        gtk_widget_add_css_class(refresh, "flat");
        auto serverButton = gtk_button_new_with_label("Server status");
        gtk_widget_add_css_class(serverButton, "flat");
        gtk_widget_set_tooltip_text(serverButton, "Version, uptime, connections and what is running on the server now");
        gtk_box_append(GTK_BOX(explorer), serverButton);
        g_signal_connect_swapped(serverButton, "clicked", G_CALLBACK(+[](ArangoView* view) {
            if (!view->session) return;
            ServerWindow::open(GTK_WINDOW(view->window), "ArangoDB", [current = view->session](GCancellable* cancel) { return current->serverStatus(cancel); });
        }), this);
        // Services: Foxx services and user-defined AQL functions (README, ArangoDB services).
        auto servicesButton = gtk_button_new_with_label("Services");
        gtk_widget_add_css_class(servicesButton, "flat");
        gtk_widget_set_tooltip_text(servicesButton, "Foxx microservices mounted in this database and user-defined AQL functions");
        gtk_box_append(GTK_BOX(explorer), servicesButton);
        g_signal_connect_swapped(servicesButton, "clicked", G_CALLBACK(+[](ArangoView* view) {
            if (!view->session) return;
            InsightWindow::open(GTK_WINDOW(view->window), "ArangoDB services", "Foxx services and AQL functions",
                [current = view->session](GCancellable* cancel) { return ArangoServices::report(current->services(cancel)); });
        }), this);
        // Search: views, analyzers and vector indexes (README, ArangoDB search).
        auto searchButton = gtk_button_new_with_label("Search");
        gtk_widget_add_css_class(searchButton, "flat");
        gtk_widget_set_tooltip_text(searchButton, "ArangoSearch and search-alias views ranked by BM25, vector indexes by their metric, and how an analyzer splits text");
        gtk_box_append(GTK_BOX(explorer), searchButton);
        g_signal_connect_swapped(searchButton, "clicked", G_CALLBACK(+[](ArangoView* view) {
            if (!view->session) return;
            SearchWindow::open(GTK_WINDOW(view->window), "ArangoDB search", "Views, vector indexes and analyzers", "View, vector index or analyzer",
                "parcel shipment   or   [0.1, 0.2, 0.3]",
                [current = view->session](GCancellable* cancel, const std::string& target, const std::string& text, bool run, std::vector<std::string>& targets) {
                    const auto reading = current->searchTargets(cancel);
                    for (const auto& v : reading.views) targets.push_back(ArangoSearch::targetName(v));
                    for (const auto& v : reading.vectors) targets.push_back(ArangoSearch::targetName(v));
                    for (const auto& a : reading.analyzers) targets.push_back(ArangoSearch::targetName(a));
                    const auto chosen = std::ranges::find(targets, target) != targets.end() ? target : targets.empty() ? "" : targets.front();
                    if (run && !chosen.empty()) {
                        for (const auto& v : reading.views)
                            if (ArangoSearch::targetName(v) == chosen) {
                                const auto found = current->searchView(v, text, SearchHits::defaultLimit, cancel);
                                return ArangoSearch::report(reading, &found, "");
                            }
                        for (const auto& v : reading.vectors)
                            if (ArangoSearch::targetName(v) == chosen) {
                                const auto found = current->searchVector(v, text, SearchHits::defaultLimit, cancel);
                                return ArangoSearch::report(reading, &found, "");
                            }
                        for (const auto& a : reading.analyzers)
                            if (ArangoSearch::targetName(a) == chosen) {
                                const auto split = current->tokens(a.name, text, cancel);
                                return ArangoSearch::report(reading, nullptr, "", &a, &split);
                            }
                    }
                    return ArangoSearch::report(reading, nullptr, "");
                });
        }), this);
        // Collections: every index, the collection figures and schema rules (README, ArangoDB collections).
        auto collectionsButton = gtk_button_new_with_label("Collection details");
        gtk_widget_add_css_class(collectionsButton, "flat");
        gtk_widget_set_tooltip_text(collectionsButton, "Indexes of every type with their options and memory, document counts and sizes, and JSON Schema rules");
        gtk_box_append(GTK_BOX(explorer), collectionsButton);
        g_signal_connect_swapped(collectionsButton, "clicked", G_CALLBACK(+[](ArangoView* view) {
            if (!view->session) return;
            InsightWindow::open(GTK_WINDOW(view->window), "ArangoDB collections", "Indexes, figures and schema rules",
                [current = view->session](GCancellable* cancel) { return ArangoCollections::report(current->collectionDetails(cancel)); });
        }), this);
        // Queries: running and slow AQL queries and the tracking settings (README, ArangoDB queries). Read only.
        auto queriesButton = gtk_button_new_with_label("Queries");
        gtk_widget_add_css_class(queriesButton, "flat");
        gtk_widget_set_tooltip_text(queriesButton, "AQL queries running now and recent slow ones with their bind variables, and the query tracking settings");
        gtk_box_append(GTK_BOX(explorer), queriesButton);
        g_signal_connect_swapped(queriesButton, "clicked", G_CALLBACK(+[](ArangoView* view) {
            if (!view->session) return;
            InsightWindow::open(GTK_WINDOW(view->window), "ArangoDB queries", "Running and slow AQL queries",
                [current = view->session](GCancellable* cancel) { return ArangoQueries::report(current->queries(cancel)); });
        }), this);
        gtk_box_append(GTK_BOX(explorer), capsLabel("Graphs"));
        graphs = gtk_list_box_new();
        gtk_widget_add_css_class(graphs, "object-list");
        gtk_box_append(GTK_BOX(explorer), scroll(graphs, 96));
        loadGraphs = button(explorer, "Load graphs", G_CALLBACK(+[](ArangoView* view) {
            if (!view->session) return;
            auto result = std::make_shared<std::vector<ArangoWorkspace::Graph>>();
            view->work("Reading named graphs…", [result, session = view->session](GCancellable* cancel) {
                *result = session->graphs(cancel);
            }, [view, result] {
                const auto index = selected(view->graphs);
                const auto previous = index < 0 ? std::string{} : view->graphEntries.at(index).name;
                view->changing = true;
                clear(view->graphs);
                view->graphEntries = std::move(*result);
                for (const auto& graph : view->graphEntries) gtk_list_box_append(GTK_LIST_BOX(view->graphs), caption(graph.name));
                const auto retained = std::ranges::find(view->graphEntries, previous, &ArangoWorkspace::Graph::name);
                if (retained != view->graphEntries.end()) {
                    const auto row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(view->graphs),
                        std::distance(view->graphEntries.begin(), retained));
                    gtk_list_box_select_row(GTK_LIST_BOX(view->graphs), row);
                }
                view->changing = false;
                view->graph();
                set(view->notice, std::to_string(view->graphEntries.size()) + " named graphs");
            });
        }));
        gtk_widget_add_css_class(loadGraphs, "flat");
        sidebarRoot = explorer;

        // Content: the filter row, documents, the selected document; or a named graph.
        auto details = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        gtk_widget_add_css_class(details, "engine-content");
        views = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
        button(views, "Documents", G_CALLBACK(+[](ArangoView* view) { view->setMode(false); }));
        button(views, "AQL", G_CALLBACK(+[](ArangoView* view) { view->setMode(true); }));
        gtk_box_append(GTK_BOX(details), toolbarRow(segmented(views), {}));
        heading = caption("Documents");
        gtk_widget_add_css_class(heading, "fact-caption");
        gtk_box_append(GTK_BOX(details), heading);
        documentPanel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        StagedDocumentEdits::Host editHost;
        editHost.window = window;
        editHost.work = [this](const char* caption, std::function<void(GCancellable*)> background, std::function<void()> done) {
            work(caption, std::move(background), std::move(done));
        };
        editHost.idle = [this] { return !operation && session != nullptr; };
        editHost.say = [this](const std::string& message) { set(notice, message); };
        editHost.engine = [this] { return editEngine(); };
        editHost.connection = [this] { return session ? "ArangoDB · " + session->name() : std::string(); };
        editHost.production = [this] { return productionConnection(); };
        editHost.collection = [this]() -> std::optional<std::string> {
            if (!collections || !graphs) return std::nullopt;
            const auto index = selected(collections);
            if (aqlMode || !session || selected(graphs) >= 0 || index < 0 || static_cast<size_t>(index) >= collectionEntries.size()) return std::nullopt;
            return collectionEntries[index].name;
        };
        editHost.selectedKey = [this]() -> std::optional<std::string> {
            if (!documents) return std::nullopt;
            const auto index = selected(documents);
            if (index < 0 || static_cast<size_t>(index) >= preview.documents.size()) return std::nullopt;
            return ArangoDocumentEdits::keyOf(preview.documents[index].json);
        };
        editHost.reload = [this](const std::string& message) {
            // After the apply's operation has finished: read the page again, then say what happened.
            afterOperation([this, message] {
                if (selected(collections) >= 0) read(page);
                afterOperation([this, message] { set(notice, message); });
            });
        };
        edits = std::make_unique<StagedDocumentEdits>(std::move(editHost));
        gtk_box_append(GTK_BOX(documentPanel), edits->widget());
        auto tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        field = gtk_entry_new();
        filter = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(field), "Filter field");
        gtk_entry_set_placeholder_text(GTK_ENTRY(filter), "JSON value");
        gtk_widget_add_css_class(filter, "mono");
        gtk_widget_set_hexpand(filter, true);
        gtk_box_append(GTK_BOX(tools), field);
        gtk_box_append(GTK_BOX(tools), filter);
        browse = button(tools, "Browse", G_CALLBACK(+[](ArangoView* view) { view->read(0); }));
        gtk_widget_add_css_class(browse, "suggested-action");
        gtk_box_append(GTK_BOX(documentPanel), tools);
        auto paging = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        previous = button(paging, "Previous page", G_CALLBACK(+[](ArangoView* view) {
            if (gtk_widget_is_sensitive(view->previous)) view->read(view->page - 1);
        }));
        next = button(paging, "Next page", G_CALLBACK(+[](ArangoView* view) {
            if (gtk_widget_is_sensitive(view->next)) view->read(view->page + 1);
        }));
        copy = button(paging, "Copy JSON", G_CALLBACK(+[](ArangoView* view) {
            const auto index = selected(view->documents);
            if (index < 0) return;
            gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(view->window)), view->preview.documents.at(index).json.c_str());
            set(view->notice, "Document copied.");
        }));
        for (auto tool : {previous, next, copy}) gtk_widget_add_css_class(tool, "tool");
        gtk_box_append(GTK_BOX(documentPanel), paging);
        previousRead = caption("Previous read · Browse to apply the edited filter.");
        gtk_widget_add_css_class(previousRead, "note");
        gtk_label_set_wrap(GTK_LABEL(previousRead), true);
        gtk_box_append(GTK_BOX(documentPanel), previousRead);
        auto split = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_add_css_class(split, "card-table");
        gtk_widget_set_vexpand(split, true);
        documents = gtk_list_box_new();
        gtk_widget_add_css_class(documents, "document-list");
        auto documentScroll = scroll(documents, 120);
        gtk_widget_set_size_request(documentScroll, 300, -1);
        gtk_widget_add_css_class(documentScroll, "document-column");
        gtk_box_append(GTK_BOX(split), documentScroll);
        auto documentDetail = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_widget_set_hexpand(documentDetail, true);
        edgeEndpoints = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_widget_set_visible(edgeEndpoints, false);
        gtk_box_append(GTK_BOX(documentDetail), edgeEndpoints);
        inspector = gtk_text_view_new();
        gtk_text_view_set_editable(GTK_TEXT_VIEW(inspector), false);
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(inspector), true);
        gtk_widget_add_css_class(inspector, "field-tree");
        gtk_box_append(GTK_BOX(documentDetail), scroll(inspector, 180));
        gtk_box_append(GTK_BOX(split), documentDetail);
        gtk_box_append(GTK_BOX(documentPanel), split);
        gtk_widget_set_vexpand(documentPanel, true);
        gtk_box_append(GTK_BOX(details), documentPanel);
        graphContent = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
        graphPanel = scroll(graphContent, 120);
        // The graph explorer opens from above the graph's collections (README, ArangoDB graph).
        explore = gtk_button_new_with_label("Explore graph…");
        gtk_widget_set_halign(explore, GTK_ALIGN_START);
        gtk_widget_add_css_class(explore, "suggested-action");
        gtk_widget_set_tooltip_text(explore, "Draw a document's neighbours, expand them by clicking, or find the shortest path between two documents");
        g_signal_connect_swapped(explore, "clicked", G_CALLBACK(+[](ArangoView* view) { view->exploreGraph(); }), this);
        gtk_box_append(GTK_BOX(details), explore);
        gtk_box_append(GTK_BOX(details), graphPanel);

        aqlPanel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_widget_set_vexpand(aqlPanel, true);
        auto aqlCaption = caption("AQL query · read-only, checked by ArangoDB before it runs");
        gtk_widget_add_css_class(aqlCaption, "fact-caption");
        gtk_box_append(GTK_BOX(aqlPanel), aqlCaption);
        aqlEditor = gtk_text_view_new();
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(aqlEditor), true);
        gtk_widget_add_css_class(aqlEditor, "sql-editor");
        gtk_accessible_update_property(GTK_ACCESSIBLE(aqlEditor), GTK_ACCESSIBLE_PROPERTY_LABEL, "AQL query", -1);
        auto editorScroll = gtk_scrolled_window_new();
        gtk_widget_add_css_class(editorScroll, "editor-frame");
        gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(editorScroll), 130);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(editorScroll), aqlEditor);
        gtk_box_append(GTK_BOX(aqlPanel), editorScroll);
        aqlParameters = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(aqlParameters), R"(Bind parameters (JSON), like {"state": "received"})");
        gtk_widget_add_css_class(aqlParameters, "mono");
        gtk_accessible_update_property(GTK_ACCESSIBLE(aqlParameters), GTK_ACCESSIBLE_PROPERTY_LABEL, "AQL bind parameters", -1);
        gtk_box_append(GTK_BOX(aqlPanel), aqlParameters);
        auto aqlTools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        runAqlButton = button(aqlTools, "Run", G_CALLBACK(+[](ArangoView* view) { view->runAql(false); }));
        gtk_widget_add_css_class(runAqlButton, "suggested-action");
        explainAqlButton = button(aqlTools, "Explain", G_CALLBACK(+[](ArangoView* view) { view->runAql(true); }));
        profileAqlButton = button(aqlTools, "Profile", G_CALLBACK(+[](ArangoView* view) { view->profileAql(); }));
        gtk_widget_set_tooltip_text(profileAqlButton, "Run the query with profiling and show each plan step's own time and row counts");
        queries = std::make_unique<EngineQueryLibrary>(connectionLibrary(), "arango", aqlEditor, QueryLanguage::aql,
            [this] { if (gtk_widget_is_sensitive(runAqlButton)) runAql(false); }, aqlParameters);
        queries->report = [this](const std::string& message) { set(notice, message); };
        gtk_box_append(GTK_BOX(aqlTools), queries->widget());
        gtk_box_append(GTK_BOX(aqlPanel), aqlTools);
        aqlSummary = caption("Run a query to see its results here. ArangoDB checks each query, and one that would change data is refused.");
        gtk_label_set_wrap(GTK_LABEL(aqlSummary), true);
        gtk_label_set_ellipsize(GTK_LABEL(aqlSummary), PANGO_ELLIPSIZE_NONE);
        gtk_widget_add_css_class(aqlSummary, "note");
        gtk_box_append(GTK_BOX(aqlPanel), aqlSummary);
        resultSplit = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_add_css_class(resultSplit, "card-table");
        gtk_widget_set_vexpand(resultSplit, true);
        aqlRows = gtk_list_box_new();
        gtk_widget_add_css_class(aqlRows, "document-list");
        gtk_accessible_update_property(GTK_ACCESSIBLE(aqlRows), GTK_ACCESSIBLE_PROPERTY_LABEL, "AQL results", -1);
        auto rowScroll = scroll(aqlRows, 120);
        gtk_widget_set_size_request(rowScroll, 300, -1);
        gtk_widget_add_css_class(rowScroll, "document-column");
        gtk_box_append(GTK_BOX(resultSplit), rowScroll);
        auto rowDetail = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_widget_set_hexpand(rowDetail, true);
        aqlJson = gtk_text_view_new();
        gtk_text_view_set_editable(GTK_TEXT_VIEW(aqlJson), false);
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(aqlJson), true);
        gtk_widget_add_css_class(aqlJson, "field-tree");
        gtk_box_append(GTK_BOX(rowDetail), scroll(aqlJson, 180));
        aqlCopy = button(rowDetail, "Copy JSON", G_CALLBACK(+[](ArangoView* view) {
            const auto index = selected(view->aqlRows);
            if (index < 0) return;
            gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(view->window)), view->aqlResult.rows.at(index).json.c_str());
            set(view->notice, "Result copied.");
        }));
        gtk_widget_add_css_class(aqlCopy, "tool");
        gtk_widget_set_halign(aqlCopy, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(resultSplit), rowDetail);
        gtk_box_append(GTK_BOX(aqlPanel), resultSplit);
        planList = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_widget_add_css_class(planList, "engine-content");
        planScroll = scroll(planList, 160);
        gtk_widget_add_css_class(planScroll, "card-table");
        gtk_widget_set_visible(planScroll, false);
        gtk_box_append(GTK_BOX(aqlPanel), planScroll);
        gtk_box_append(GTK_BOX(details), aqlPanel);
        g_signal_connect_swapped(gtk_text_view_get_buffer(GTK_TEXT_VIEW(aqlEditor)), "changed",
            G_CALLBACK(+[](ArangoView* view) { view->controls(); }), this);
        g_signal_connect_swapped(aqlRows, "row-selected", G_CALLBACK(+[](ArangoView* view) { view->showAqlRow(); }), this);

        auto layout = details;
        for (auto entry : {address, field, filter})
            g_signal_connect_swapped(entry, "changed", G_CALLBACK(+[](ArangoView* view) { view->controls(); }), this);
        g_signal_connect_swapped(graphs, "row-selected", G_CALLBACK(+[](ArangoView* view) {
            if (view->edits && selected(view->graphs) >= 0) view->edits->reset();
            view->graph();
        }), this);
        g_signal_connect_swapped(documents, "row-selected", G_CALLBACK(+[](ArangoView* view) {
            view->showSelectedDocument();
        }), this);
        g_signal_connect(collections, "row-selected", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, gpointer data) {
            auto view = static_cast<ArangoView*>(data);
            view->openCollection(row);
        }), this);
        pageRoot = layout;
        bindWorkspaceShortcuts(layout, browse, cancel);
        controls();
    }
};
