#pragma once

#include "engine_page.hpp"
#include "engine_query.hpp"
#include "plan_steps.hpp"
#include "server_window.hpp"
#include "insight_window.hpp"
#include "search_window.hpp"
#include "result_chart.hpp"
#include "workspace_shortcut.hpp"
#include "sql_language.hpp"

#include "cql_workspace.hpp"
#include "relational_grid.hpp"
#include "engine_changes_view.hpp"

#include <functional>

class CqlView : public EnginePage {
    enum class Mode { rows, columns, indexes, query };
    enum class PageMove { first, previous, next };
    // always: the main-thread part runs even when the operation was cancelled (row edits say what an apply wrote).
    struct Job { std::function<void(GCancellable*)> run; std::function<void()> show; std::string error; bool always = false; };
    GtkWindow* window;
    GApplication* app;
    GtkWidget *address, *status, *title, *connectButton, *disconnect, *picker, *refresh, *read, *structure;
    GtkWidget *indexes, *consistencyPicker{};
    // The read consistency for rows, queries, traces and write times (README, Cassandra consistency).
    std::string readLevel = "LOCAL_ONE";
    GtkWidget *run, *previous, *next, *cancel, *copy, *exportCsv, *exportJson, *editor, *grid, *resultTitle, *chart{};
    std::unique_ptr<EngineQueryLibrary> queries;
    GCancellable* operation = nullptr;
    std::shared_ptr<const CqlWorkspace> session;
    Result catalogue;
    CqlWorkspace::Page results;
    ResultGridOptions gridOptions;
    Mode activeMode = Mode::rows;
    std::string activeSource;
    unsigned page = 0;
    std::string pageStart;
    std::vector<std::string> previousStarts;
    // Reviewed row edits (README, Cassandra and ScyllaDB row edits): off until turned on for the open table.
    std::unique_ptr<StagedRowEdits> edits;

    static GtkWidget* caption(const char* message) {
        auto label = gtk_label_new(message);
        gtk_label_set_xalign(GTK_LABEL(label), 0);
        gtk_label_set_wrap(GTK_LABEL(label), true);
        return label;
    }
    void message(const std::string& value) const { gtk_label_set_text(GTK_LABEL(status), value.c_str()); }
    static GtkWidget* button(GtkWidget* parent, const char* label, GCallback action, CqlView* view) {
        auto widget = gtk_button_new_with_label(label);
        gtk_box_append(GTK_BOX(parent), widget);
        g_signal_connect_swapped(widget, "clicked", action, view);
        return widget;
    }
    std::string input() const { return gtk_editable_get_text(GTK_EDITABLE(address)); }
    std::string table() const {
        auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(picker));
        return index < catalogue.rows.size() ? catalogue.rows[index][0] : "";
    }
    std::string query() const {
        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
        GtkTextIter start, end;
        gtk_text_buffer_get_bounds(buffer, &start, &end);
        std::unique_ptr<char, decltype(&g_free)> text(gtk_text_buffer_get_text(buffer, &start, &end, true), g_free);
        return text.get();
    }
    void controls() const {
        const bool idle = !operation, live = session != nullptr;
        gtk_widget_set_sensitive(address, idle);
        gtk_button_set_label(GTK_BUTTON(connectButton), live ? "Switch connection" : "Connect");
        gtk_widget_set_sensitive(connectButton, idle && !input().empty());
        for (auto widget : {disconnect, picker, refresh, editor}) gtk_widget_set_sensitive(widget, idle && live);
        if (queries) queries->setSensitive(idle && live);
        for (auto widget : {read, structure, indexes}) gtk_widget_set_sensitive(widget, idle && live && !table().empty());
        if (consistencyPicker) gtk_widget_set_sensitive(consistencyPicker, idle);
        const auto text = idle && live ? query() : std::string{};
        gtk_widget_set_sensitive(run, idle && live && !SQLLanguage::trim(text).empty());
        const bool canPage = idle && live && activeSource == (activeMode == Mode::query ? text : table());
        gtk_widget_set_sensitive(previous, canPage && !previousStarts.empty());
        gtk_widget_set_sensitive(next, canPage && !results.next.empty());
        for (auto widget : {copy, exportCsv, exportJson}) gtk_widget_set_sensitive(widget, idle && !results.rows.columns.empty());
        if (chart) gtk_widget_set_sensitive(chart, idle && !results.rows.rows.empty());
        gtk_widget_set_visible(cancel, !idle);
        if (edits) edits->refresh();
    }
    // The engine for staged row edits, bound to the session open now.
    std::optional<StagedRowEdits::Engine> editEngine() const {
        if (!session) return std::nullopt;
        StagedRowEdits::Engine engine;
        engine.name = session->engine;
        engine.castNote = CqlEdits::valueNote();
        engine.guidance = CqlEdits::guidance(session->engine);
        engine.describe = [current = session](const std::string& name, GCancellable* cancel) { return current->describe(name, cancel); };
        engine.capture = [current = session](const std::string& name, EngineChanges::Kind kind, const std::vector<EngineChanges::Cell>& key,
                                             GCancellable* cancel) { return current->capture(name, kind, key, cancel); };
        engine.statements = [current = session](const EngineChanges::Table& table, const EngineChanges::Change& change) {
            return current->statements(table, change);
        };
        engine.apply = [current = session, level = readLevel](const std::vector<EngineChanges::Change>& batch, GCancellable* cancel) {
            current->apply(batch, cancel, level);
        };
        engine.reviewValues = [current = session](const EngineChanges::Table& table, const EngineChanges::Change& change) {
            return current->reviewValues(table, change);
        };
        return engine;
    }
    bool productionConnection() const {
        if (!saved || !connectionLibrary() || saved->activeConnection().empty()) return false;
        const auto item = connectionLibrary()->find(saved->activeConnection());
        return item && item->production;
    }
    void work(const char* name, std::function<void(GCancellable*)> runJob, std::function<void()> show, bool always = false) {
        if (operation) return;
        operation = g_cancellable_new();
        controls();
        message(name);
        g_application_hold(app);
        auto task = g_task_new(pageRoot, operation, +[](GObject*, GAsyncResult* asyncResult, gpointer data) {
            auto view = static_cast<CqlView*>(data);
            auto job = static_cast<Job*>(g_task_get_task_data(G_TASK(asyncResult)));
            const bool visible = view->pageShown;
            if (visible) {
                if (g_cancellable_is_cancelled(view->operation) && !job->always) view->message("CQL request cancelled.");
                else if (!job->error.empty()) view->message(job->error);
                else job->show();
            }
            g_clear_object(&view->operation);
            if (visible) view->controls();
            g_application_release(view->app);
        }, this);
        g_task_set_task_data(task, new Job{std::move(runJob), std::move(show), {}, always}, +[](gpointer data) {
            delete static_cast<Job*>(data);
        });
        g_task_run_in_thread(task, +[](GTask* task, gpointer, gpointer data, GCancellable* token) {
            auto job = static_cast<Job*>(data);
            try { if (!g_cancellable_is_cancelled(token) || job->always) job->run(token); }
            catch (const std::exception& error) { job->error = error.what(); }
            g_task_return_boolean(task, true);
        });
        g_object_unref(task);
    }
    // The result row ticked in the grid, as an index into results, or nullopt when none is.
    std::optional<size_t> selectedRow() const {
        std::function<GtkWidget*(GtkWidget*)> find = [&](GtkWidget* widget) -> GtkWidget* {
            if (GTK_IS_COLUMN_VIEW(widget)) return widget;
            for (auto child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child))
                if (auto found = find(child)) return found;
            return nullptr;
        };
        auto view = find(grid);
        if (!view) return std::nullopt;
        auto model = gtk_column_view_get_model(GTK_COLUMN_VIEW(view));
        std::unique_ptr<GtkBitset, decltype(&gtk_bitset_unref)> picked(gtk_selection_model_get_selection(model), gtk_bitset_unref);
        if (gtk_bitset_is_empty(picked.get())) return std::nullopt;
        std::unique_ptr<GObject, decltype(&g_object_unref)> item(G_OBJECT(g_list_model_get_item(G_LIST_MODEL(model), gtk_bitset_get_minimum(picked.get()))), g_object_unref);
        if (!item || !GTK_IS_STRING_OBJECT(item.get())) return std::nullopt;
        const auto index = g_ascii_strtoull(gtk_string_object_get_string(GTK_STRING_OBJECT(item.get())), nullptr, 10);
        return index < results.rows.rows.size() ? std::optional<size_t>(index) : std::nullopt;
    }
    // The table the current rows came from: the browsed table, or the one a SELECT on this keyspace reads.
    std::string resultTable() const {
        if (activeSource.empty()) return "";
        if (activeMode == Mode::rows) return activeSource;
        if (activeMode != Mode::query || !session) return "";
        const auto [space, name] = CqlModel::target(activeSource);
        return space.empty() || space == session->keyspaceName() ? name : "";
    }
    // Write time and TTL (README, Cassandra cells): the ticked row read again by its primary key.
    void showCellTimes() {
        if (!session) return;
        const auto row = selectedRow();
        const auto table = resultTable();
        if (!row) { message("Tick a row in the results to read its write times and TTLs."); return; }
        if (table.empty()) { message("Write times need rows read from one table of this keyspace: browse a table, or run a SELECT on one."); return; }
        auto values = std::make_shared<std::map<std::string, std::string>>();
        for (size_t c = 0; c < results.rows.columns.size(); ++c)
            (*values)[results.rows.columns[c]] = results.rows.isNull(*row, c) ? "NULL" : results.rows.rows[*row][c];
        InsightWindow::open(GTK_WINDOW(window), "Cassandra write time and TTL", table + " · when each cell was written and when it expires",
            [current = session, table, values, level = readLevel](GCancellable* cancel) {
                const auto read = current->cellTimes(table, [values](const std::string& column) {
                    return values->contains(column) ? std::optional(values->at(column)) : std::nullopt;
                }, level, cancel);
                return CqlCells::report(table, read.key, read.cells, CqlCells::now());
            });
    }
    void display(CqlWorkspace::Page value) {
        if (auto previous = gtk_widget_get_first_child(grid)) gtk_box_remove(GTK_BOX(grid), previous);
        if (value.rows.columns != results.rows.columns) gridOptions = {};
        results = std::move(value);
        if (!results.rows.columns.empty()) gtk_box_append(GTK_BOX(grid), relationalGrid(results.rows, &gridOptions));
    }
    void resetResults() {
        activeSource.clear();
        page = 0;
        pageStart.clear();
        previousStarts.clear();
        display({});
        gtk_label_set_text(GTK_LABEL(resultTitle), "Results");
        announceObject({});
    }
    void showCatalogue(CqlWorkspace::Catalogue value) {
        const auto previous = table();
        catalogue = std::move(value.tables);
        if (queries) {
            queries->catalog.clear();
            for (const auto& row : catalogue.rows) queries->catalog.push_back({row[0], row[0], "Table"});
        }
        auto labels = gtk_string_list_new(nullptr);
        guint selected = catalogue.rows.empty() ? GTK_INVALID_LIST_POSITION : 0;
        for (size_t index = 0; index < catalogue.rows.size(); ++index) {
            const auto& row = catalogue.rows[index];
            if (row[0] == previous) selected = index;
            const auto label = row[0] + (row[1] == "0" ? " · No default TTL" : " · TTL " + row[1] + " s") +
                " · GC grace " + row[2] + " s";
            gtk_string_list_append(labels, label.c_str());
        }
        gtk_drop_down_set_model(GTK_DROP_DOWN(picker), G_LIST_MODEL(labels));
        g_object_unref(labels);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(picker), selected);
        resetResults();
        message(std::to_string(catalogue.rows.size()) + " tables" +
            (value.cluster.empty() ? "" : " · " + value.cluster) + " · " + value.version);
    }
    void open() {
        struct Opened { std::shared_ptr<const CqlWorkspace> workspace; CqlWorkspace::Catalogue catalogue; };
        auto pending = std::make_shared<Opened>();
        const auto source = input();
        work("Discovering tables…", [source, pending](GCancellable* cancel) {
            pending->workspace = std::make_shared<const CqlWorkspace>(source);
            pending->catalogue = pending->workspace->discover(cancel);
        }, [this, pending, source] {
            session = std::move(pending->workspace);
            gtk_editable_set_text(GTK_EDITABLE(address), "");
            gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)), "", 0);
            gtk_drop_down_set_selected(GTK_DROP_DOWN(picker), GTK_INVALID_LIST_POSITION);
            gtk_label_set_text(GTK_LABEL(title), (session->engine + " · " + session->identity()).c_str());
            if (queries) queries->connect(session->identity());
            if (edits) edits->connectionChanged();
            showCatalogue(std::move(pending->catalogue));
            announceConnected(source, session->engine + " · " + session->identity());
        });
    }
    void refreshCatalogue() {
        if (!session) return;
        auto pending = std::make_shared<CqlWorkspace::Catalogue>();
        work("Refreshing CQL schema…", [current = session, pending](GCancellable* cancel) {
            *pending = current->discover(cancel);
        }, [this, pending] { showCatalogue(std::move(*pending)); });
    }
    void fetch(Mode mode, PageMove move = PageMove::first, std::string after = {}) {
        auto source = mode == Mode::query ? query() : table();
        if (!session || source.empty()) return;
        if (move != PageMove::first && (mode != activeMode || source != activeSource)) return;
        std::string token;
        switch (move) {
            case PageMove::first: break;
            case PageMove::previous:
                if (previousStarts.empty()) return;
                token = previousStarts.back();
                break;
            case PageMove::next:
                if (results.next.empty()) return;
                token = results.next;
                break;
        }
        auto pending = std::make_shared<CqlWorkspace::Page>();
        const auto started = g_get_monotonic_time();
        std::vector<std::string> known;
        for (const auto& row : catalogue.rows) known.push_back(row[0]);
        work("Reading CQL…", [pending, current = session, source, mode, token, move, known, level = readLevel](GCancellable* cancel) {
            if (mode == Mode::query && move == PageMove::first) {
                // Check the WHERE clause against the table's keys first, and explain what the server would refuse.
                const auto [space, name] = CqlModel::target(source);
                if (!name.empty() && (space.empty() || space == current->keyspaceName()) && std::ranges::find(known, name) != known.end()) {
                    const auto problem = CqlModel::check(current->model(name, cancel), source);
                    if (!problem.empty()) throw std::runtime_error(problem + " Add ALLOW FILTERING to run it anyway.");
                }
            }
            switch (mode) {
                case Mode::rows: *pending = current->browse(source, token, cancel, level); break;
                case Mode::columns: *pending = current->columns(source, token, cancel); break;
                case Mode::indexes: *pending = current->indexes(source, token, cancel); break;
                case Mode::query: *pending = current->query(source, token, cancel, level); break;
            }
        }, [this, pending, source, mode, move, token, started, after] {
            if (mode == Mode::query && move == PageMove::first && queries)
                queries->record(source, "", pending->rows.rows.size(), (g_get_monotonic_time() - started) / 1000);
            switch (move) {
                case PageMove::first:
                    previousStarts.clear();
                    page = 1;
                    break;
                case PageMove::previous:
                    previousStarts.pop_back();
                    --page;
                    break;
                case PageMove::next:
                    if (previousStarts.size() == 100) previousStarts.erase(previousStarts.begin());
                    previousStarts.push_back(std::move(pageStart));
                    ++page;
                    break;
            }
            pageStart = token;
            activeMode = mode;
            activeSource = source;
            display(std::move(*pending));
            const auto heading = mode == Mode::query ? "CQL results" :
                mode == Mode::columns ? source + " · Columns and keys" : mode == Mode::indexes ? source + " · Indexes" : source;
            gtk_label_set_text(GTK_LABEL(resultTitle), heading.c_str());
            if (session) announceObject({session->identity(), mode == Mode::query ? "CQL query" : source,
                mode == Mode::query ? "Query" : "Table", "Page " + std::to_string(page)});
            const auto units = mode == Mode::columns ? " columns" : mode == Mode::indexes ? " indexes" : " rows";
            message(mode == Mode::indexes && page == 1 && results.rows.rows.empty() && results.next.empty()
                ? "No secondary indexes are visible for this table."
                : "Page " + std::to_string(page) + " · " + std::to_string(results.rows.rows.size()) + units);
            if (!after.empty()) message(after);
        });
    }
    void exportResults(bool json) {
        struct Destination { GObject* parent; std::string contents; };
        auto visible = gridOptions.projected(results.rows);
        auto context = new Destination{G_OBJECT(g_object_ref(pageRoot)), json ? visible.json() : visible.csv()};
        auto dialog = gtk_file_dialog_new();
        gtk_file_dialog_set_initial_name(dialog, json ? "cql-results.json" : "cql-results.csv");
        gtk_file_dialog_save(dialog, window, nullptr, +[](GObject* source, GAsyncResult* result, gpointer data) {
            std::unique_ptr<Destination> context(static_cast<Destination*>(data));
            auto file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, nullptr);
            auto view = static_cast<CqlView*>(g_object_get_data(context->parent, "cql-workspace"));
            if (file && view && view->pageShown) {
                const bool saved = g_file_replace_contents(file, context->contents.data(), context->contents.size(), nullptr, false,
                    G_FILE_CREATE_NONE, nullptr, nullptr, nullptr);
                view->message(saved ? "Results exported." : "Could not export the results.");
            }
            if (file) g_object_unref(file);
            g_object_unref(context->parent);
        }, context);
        g_object_unref(dialog);
    }

public:
    bool verifyPaging(const auto& awaitOperation, const char* fixture) {
        if (!g_regex_match_simple(R"(\A(cassandra|scylla)://cowboy_reader:cowboy-cql-fixture@127\.0\.0\.1:[0-9]+/cowboy_cql_fixture\z)",
                                  fixture, G_REGEX_DEFAULT, G_REGEX_MATCH_DEFAULT)) return false;
        const auto click = [&](GtkWidget* control) {
            if (!gtk_widget_get_sensitive(control)) return false;
            g_signal_emit_by_name(control, "clicked");
            return awaitOperation([this] { return operation != nullptr; });
        };
        const auto currentSequence = [&]() -> std::string {
            return results.rows.rows.empty() ? "" : results.rows.rows.front().front();
        };
        gtk_editable_set_text(GTK_EDITABLE(address), fixture);
        if (!click(connectButton) || !session || table() != "shipments") return false;
        // Row edits: off on the open table, on and off again without staging anything (README, Cassandra row edits).
        const auto wait = [&] { return awaitOperation([this] { return operation != nullptr; }); };
        if (!click(read) || !edits->verifyToggle(wait, "shipments", [this] { return std::string(gtk_label_get_text(GTK_LABEL(status))); })) {
            g_printerr("CQL row edit toggle regression.\n");
            return false;
        }
        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
        const char* sql = "SELECT sequence FROM shipments WHERE depot = 'western'";
        gtk_text_buffer_set_text(buffer, sql, -1);
        if (!click(run) || page != 1 || currentSequence() != "1" || gtk_widget_get_sensitive(previous)) return false;
        if (!click(next) || page != 2 || currentSequence() != "101" || gtk_widget_get_sensitive(next)) return false;
        gtk_text_buffer_set_text(buffer, "SELECT unknown_column FROM shipments", -1);
        if (gtk_widget_get_sensitive(previous) || !click(run) || page != 2 || currentSequence() != "101" ||
            std::string_view(gtk_label_get_text(GTK_LABEL(status))).find("unknown_column") == std::string_view::npos) return false;
        gtk_text_buffer_set_text(buffer, sql, -1);
        g_signal_emit_by_name(previous, "clicked");
        if (!operation) return false;
        g_cancellable_cancel(operation);
        if (!awaitOperation([this] { return operation != nullptr; }) || page != 2 || currentSequence() != "101" ||
            g_strcmp0(gtk_label_get_text(GTK_LABEL(status)), "CQL request cancelled.") != 0) return false;
        if (!click(previous) || page != 1 || currentSequence() != "1" || gtk_widget_get_sensitive(previous)) return false;
        if (!click(next) || page != 2 || currentSequence() != "101") return false;
        if (!click(indexes) || activeMode != Mode::indexes || page != 1 || currentSequence() != "shipment_note_idx" ||
            results.rows.rows[0][2].find("target: note") == std::string::npos || gtk_widget_get_sensitive(previous) ||
            gtk_widget_get_sensitive(next)) return false;
        gtk_drop_down_set_selected(GTK_DROP_DOWN(picker), 1);
        if (table() != "warehouses" || !click(indexes) || !results.rows.rows.empty() ||
            g_strcmp0(gtk_label_get_text(GTK_LABEL(status)), "No secondary indexes are visible for this table.") != 0) return false;
        g_signal_emit_by_name(disconnect, "clicked");
        return page == 0 && !gtk_widget_get_sensitive(previous) && !gtk_widget_get_sensitive(next);
    }

    bool verifyWorkspaceControls(const auto& awaitOperation) {
        session = std::make_shared<const CqlWorkspace>("cassandra://127.0.0.1/fixture");
        CqlWorkspace::Catalogue catalog{"Fixture", "5.0", {}};
        catalog.tables.rows = {{"shipments", "3600", "864000"}, {"warehouses", "0", "864000"}};
        showCatalogue(catalog);
        controls();
        if (table() != "shipments" || !gtk_widget_get_sensitive(refresh) || gtk_widget_get_sensitive(next) ||
            gtk_widget_get_sensitive(exportJson)) return false;

        const auto seedPage = [&] {
            activeMode = Mode::rows;
            activeSource = table();
            CqlWorkspace::Page sample;
            sample.rows.columns = {"name"};
            sample.rows.rows = {{"typed preview"}};
            sample.next = "fixture-token";
            display(std::move(sample));
            controls();
        };
        seedPage();
        if (!gtk_widget_get_sensitive(next) || !gtk_widget_get_sensitive(exportCsv)) return false;
        gtk_drop_down_set_selected(GTK_DROP_DOWN(picker), 1);
        if (table() != "warehouses" || gtk_widget_get_sensitive(next) || gtk_widget_get_sensitive(exportCsv)) return false;
        seedPage();
        showCatalogue(std::move(catalog));
        controls();
        if (table() != "warehouses" || gtk_widget_get_sensitive(next) || gtk_widget_get_sensitive(exportJson)) return false;
        seedPage();
        auto current = session;
        gtk_editable_set_text(GTK_EDITABLE(address), "http://127.0.0.1/");
        if (!gtk_widget_get_sensitive(connectButton) || g_strcmp0(gtk_button_get_label(GTK_BUTTON(connectButton)), "Switch connection") != 0)
            return false;
        gtk_window_set_focus(window, nullptr);
        open();
        if (!awaitOperation([this] { return operation != nullptr; }) || session != current ||
            table() != "warehouses" || !gtk_widget_get_sensitive(next) || !gtk_widget_get_sensitive(exportCsv) ||
            !g_str_has_prefix(gtk_label_get_text(GTK_LABEL(status)), "Enter a CQL URI")) return false;
        work("Cancelling fixture…", [](GCancellable*) { }, [] { });
        if (!requestClose()) return false;
        pageShown = false;
        if (!awaitOperation([this] { return operation != nullptr; })) return false;
        pageShown = true;
        controls();
        if (!gtk_widget_get_sensitive(refresh) || !gtk_widget_get_sensitive(next)) return false;
        g_signal_emit_by_name(disconnect, "clicked");
        return !gtk_widget_get_sensitive(refresh) && !gtk_widget_get_sensitive(read);
    }

    // Leaving the page stops a running request and keeps the session, as closing the old window did.
    bool requestClose() {
        if (operation) g_cancellable_cancel(operation);
        gtk_editable_set_text(GTK_EDITABLE(address), "");
        return true;
    }

    void connectAddress(const std::string& value) {
        if (operation) return;
        gtk_editable_set_text(GTK_EDITABLE(address), value.c_str());
        open();
    }

    CqlView(GtkWindow* window, GApplication* app, EngineConnectionLibrary* library = nullptr)
        : EnginePage(library), window(window), app(app) {
        auto panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        gtk_widget_add_css_class(panel, "engine-content");
        pageRoot = panel;
        // Connection controls; the shell shows them from the sidebar's connection menu.
        title = caption("Cassandra and ScyllaDB · Not connected");
        auto connection = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        address = gtk_password_entry_new();
        gtk_widget_set_tooltip_text(address, "CQL connection URI with a keyspace");
        gtk_widget_set_hexpand(address, true);
        gtk_box_append(GTK_BOX(connection), address);
        connectButton = button(connection, "Connect", G_CALLBACK(+[](CqlView* self) { self->open(); }), this);
        gtk_widget_add_css_class(connectButton, "suggested-action");
        disconnect = button(connection, "Disconnect", G_CALLBACK(+[](CqlView* self) {
            self->session.reset();
            if (self->edits) self->edits->connectionChanged();
            gtk_editable_set_text(GTK_EDITABLE(self->address), "");
            self->catalogue = {};
            gtk_drop_down_set_model(GTK_DROP_DOWN(self->picker), nullptr);
            gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(self->editor)), "", 0);
            if (self->queries) self->queries->connect("");
            self->resetResults();
            gtk_label_set_text(GTK_LABEL(self->title), "Cassandra and ScyllaDB · Not connected");
            self->message("Enter a CQL connection URI.");
            self->announceDisconnected();
            self->controls();
        }), this);
        auto area = connectionArea(title, connection);
        attachSavedConnections("cql", {CqlWorkspace::splitPassword, CqlWorkspace::withPassword, CqlWorkspace::signsIn},
            [this](const std::string& value) { connectAddress(value); }, [this] { return input(); }, connection);

        // Sidebar: the keyspace's tables.
        auto tables = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_add_css_class(tables, "sidebar-objects");
        gtk_box_append(GTK_BOX(tables), capsLabel("Tables"));
        picker = gtk_drop_down_new(nullptr, nullptr);
        gtk_accessible_update_property(GTK_ACCESSIBLE(picker), GTK_ACCESSIBLE_PROPERTY_LABEL, "Table", -1);
        gtk_box_append(GTK_BOX(tables), picker);
        refresh = button(tables, "Refresh schema", G_CALLBACK(+[](CqlView* self) { self->refreshCatalogue(); }), this);
        gtk_widget_add_css_class(refresh, "flat");
        auto serverButton = gtk_button_new_with_label("Server status");
        gtk_widget_add_css_class(serverButton, "flat");
        gtk_widget_set_tooltip_text(serverButton, "Version, uptime, connections and what is running on the server now");
        gtk_box_append(GTK_BOX(tables), serverButton);
        g_signal_connect_swapped(serverButton, "clicked", G_CALLBACK(+[](CqlView* view) {
            if (!view->session) return;
            ServerWindow::open(GTK_WINDOW(view->window), "Cassandra and ScyllaDB", [current = view->session](GCancellable* cancel) { return current->serverStatus(cancel); });
        }), this);
        // The data model card and the tracing timeline (README, Cassandra data model and tracing).
        auto modelButton = gtk_button_new_with_label("Data model");
        gtk_widget_add_css_class(modelButton, "flat");
        gtk_widget_set_tooltip_text(modelButton, "The partition key, the clustering order, and the queries this table can answer");
        gtk_box_append(GTK_BOX(tables), modelButton);
        g_signal_connect_swapped(modelButton, "clicked", G_CALLBACK(+[](CqlView* view) {
            const auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(view->picker));
            if (!view->session || index >= view->catalogue.rows.size()) return;
            const auto row = view->catalogue.rows[index];
            auto model = std::make_shared<CqlModel::Model>();
            InsightWindow::open(GTK_WINDOW(view->window), "Cassandra data model", row[0] + " · how its rows are partitioned and sorted",
                [current = view->session, row, model](GCancellable* cancel) {
                    *model = current->model(row[0], cancel);
                    return CqlModel::report(*model, std::atoi(row[1].c_str()), std::atoi(row[2].c_str()));
                },
                [view, model](const std::shared_ptr<InsightWindow::State>& state, const std::string& key) {
                    if (key != "query" || model->table.empty()) return;
                    gtk_window_destroy(GTK_WINDOW(state->window));
                    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view->editor)), CqlModel::partitionQuery(*model).c_str(), -1);
                    view->message("A one-partition query is in the editor. Replace each ? with a value and run it.");
                });
        }), this);
        auto traceButton = gtk_button_new_with_label("Trace query");
        gtk_widget_add_css_class(traceButton, "flat");
        gtk_widget_set_tooltip_text(traceButton, "Runs the query in the editor once with tracing on and draws every step the coordinator and replicas recorded");
        gtk_box_append(GTK_BOX(tables), traceButton);
        g_signal_connect_swapped(traceButton, "clicked", G_CALLBACK(+[](CqlView* view) {
            const auto source = view->query();
            if (!view->session || source.empty()) return;
            InsightWindow::open(GTK_WINDOW(view->window), "Cassandra trace", "How the query travelled",
                [current = view->session, source, level = view->readLevel](GCancellable* cancel) { return CqlTrace::report(current->trace(source, cancel, level)); });
        }), this);
        // Search: SAI indexes and vector columns, nearest rows with ANN OF (README, Cassandra search).
        auto searchButton = gtk_button_new_with_label("Search");
        gtk_widget_add_css_class(searchButton, "flat");
        gtk_widget_set_tooltip_text(searchButton, "Secondary and storage-attached indexes, vector columns, and nearest neighbours with ANN OF on Cassandra 5");
        gtk_box_append(GTK_BOX(tables), searchButton);
        g_signal_connect_swapped(searchButton, "clicked", G_CALLBACK(+[](CqlView* view) {
            if (!view->session) return;
            SearchWindow::open(GTK_WINDOW(view->window), "Cassandra search", view->session->keyspaceName() + " · indexes and vector columns", "Vector column",
                "[0.1, 0.2, 0.3]",
                [current = view->session](GCancellable* cancel, const std::string& target, const std::string& text, bool run, std::vector<std::string>& targets) {
                    const auto reading = current->searchTargets(cancel);
                    for (const auto& v : reading.vectors) targets.push_back(CqlSearch::targetName(v));
                    const auto chosen = std::ranges::find(targets, target) != targets.end() ? target : targets.empty() ? "" : targets.front();
                    if (run && !chosen.empty())
                        for (const auto& v : reading.vectors)
                            if (CqlSearch::targetName(v) == chosen) {
                                const auto found = current->searchVector(reading, v, text, SearchHits::defaultLimit, cancel);
                                return CqlSearch::report(reading, &found, "");
                            }
                    return CqlSearch::report(reading, nullptr, "");
                });
        }), this);
        // The cluster card, hot spots and node health (README, Cassandra cluster), a table's options and the keyspace's
        // types, views and functions (README, Cassandra schema), and the ticked row's write times (README, Cassandra cells).
        const auto flat = [&](const char* label, const char* tip, GCallback action) {
            auto widget = gtk_button_new_with_label(label);
            gtk_widget_add_css_class(widget, "flat");
            gtk_widget_set_tooltip_text(widget, tip);
            gtk_box_append(GTK_BOX(tables), widget);
            g_signal_connect_swapped(widget, "clicked", action, this);
        };
        flat("Cluster", "Each node's data center, rack, release, tokens and schema version, and on ScyllaDB 6 each table's tablets by node",
            G_CALLBACK(+[](CqlView* view) {
                if (!view->session) return;
                InsightWindow::open(GTK_WINDOW(view->window), "Cassandra cluster", "Every node, whether they agree on the schema, and where tablets live",
                    [current = view->session](GCancellable* cancel) { return CqlCluster::report(current->topology(cancel)); });
            }));
        flat("Hot spots", "ScyllaDB's system.large_partitions, large_rows and large_cells for this keyspace", G_CALLBACK(+[](CqlView* view) {
            if (!view->session) return;
            InsightWindow::open(GTK_WINDOW(view->window), "Cassandra hot spots", view->session->keyspaceName() + " · large partitions, rows and cells",
                [current = view->session](GCancellable* cancel) { return CqlCluster::hotSpots(current->hotSpots(cancel)); });
        }));
        flat("Node health", "Pending and blocked work, cache hit rates, running compactions and connected clients from the node's virtual tables",
            G_CALLBACK(+[](CqlView* view) {
                if (!view->session) return;
                InsightWindow::open(GTK_WINDOW(view->window), "Cassandra node health", "Thread pools, caches, compactions and clients on this node",
                    [current = view->session](GCancellable* cancel) { return CqlCluster::nodeHealth(current->health(cancel)); });
            }));
        flat("Table options", "Every option the server stores for the table, each with what it does", G_CALLBACK(+[](CqlView* view) {
            const auto table = view->table();
            if (!view->session || table.empty()) return;
            InsightWindow::open(GTK_WINDOW(view->window), "Cassandra table options", table + " · compaction, compression, caching and more",
                [current = view->session, table](GCancellable* cancel) { return CqlSchema::optionsReport(current->options(table, cancel)); });
        }));
        flat("Types and views", "User-defined types, materialized views with their base tables, functions and aggregates, and the server's DESCRIBE KEYSPACE",
            G_CALLBACK(+[](CqlView* view) {
                if (!view->session) return;
                InsightWindow::open(GTK_WINDOW(view->window), "Cassandra types and views", view->session->keyspaceName() + " · types, views, functions and DESCRIBE",
                    [current = view->session](GCancellable* cancel) { return CqlSchema::objectsReport(current->objects(cancel)); });
            }));
        flat("Write time and TTL", "Reads the ticked row again by its primary key with WRITETIME() and TTL() for each cell",
            G_CALLBACK(+[](CqlView* view) { view->showCellTimes(); }));
        sidebarRoot = tables;

        // Content: Rows / Columns and keys / Indexes, the CQL editor, then results.
        auto modes = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
        read = button(modes, "Browse rows", G_CALLBACK(+[](CqlView* self) { self->fetch(Mode::rows); }), this);
        structure = button(modes, "Columns and keys", G_CALLBACK(+[](CqlView* self) { self->fetch(Mode::columns); }), this);
        indexes = button(modes, "Indexes", G_CALLBACK(+[](CqlView* self) { self->fetch(Mode::indexes); }), this);
        gtk_box_append(GTK_BOX(panel), toolbarRow(segmented(modes), {}));
        auto queryCaption = caption("CQL query · one read-only SELECT");
        gtk_widget_add_css_class(queryCaption, "fact-caption");
        gtk_box_append(GTK_BOX(panel), queryCaption);
        editor = gtk_text_view_new();
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(editor), true);
        gtk_widget_add_css_class(editor, "sql-editor");
        gtk_widget_set_tooltip_text(editor, "One read-only CQL SELECT statement");
        auto queryScroll = gtk_scrolled_window_new();
        gtk_widget_add_css_class(queryScroll, "editor-frame");
        gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(queryScroll), 80);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(queryScroll), editor);
        gtk_box_append(GTK_BOX(panel), queryScroll);
        queries = std::make_unique<EngineQueryLibrary>(connectionLibrary(), "cql", editor, QueryLanguage::cql,
            [this] { if (gtk_widget_is_sensitive(run)) fetch(Mode::query); });
        queries->report = [this](const std::string& value) { message(value); };
        gtk_box_append(GTK_BOX(panel), queries->widget());
        auto tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_box_append(GTK_BOX(panel), tools);
        run = button(tools, "Run SELECT", G_CALLBACK(+[](CqlView* self) { self->fetch(Mode::query); }), this);
        gtk_widget_add_css_class(run, "suggested-action");
        {
            std::vector<const char*> names;
            for (const auto& level : CqlCells::levels()) names.push_back(level.name.c_str());
            names.push_back(nullptr);
            consistencyPicker = gtk_drop_down_new_from_strings(names.data());
        }
        gtk_accessible_update_property(GTK_ACCESSIBLE(consistencyPicker), GTK_ACCESSIBLE_PROPERTY_LABEL, "Read consistency", -1);
        gtk_widget_set_tooltip_text(consistencyPicker, ("Read consistency: " + CqlCells::levels()[0].explanation + " " + CqlCells::vectorNote).c_str());
        gtk_box_append(GTK_BOX(tools), consistencyPicker);
        g_signal_connect_swapped(consistencyPicker, "notify::selected", G_CALLBACK(+[](CqlView* self) {
            const auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(self->consistencyPicker));
            if (index >= CqlCells::levels().size()) return;
            const auto& level = CqlCells::levels()[index];
            self->readLevel = level.name;
            gtk_widget_set_tooltip_text(self->consistencyPicker, ("Read consistency: " + level.explanation + " " + CqlCells::vectorNote).c_str());
            self->message("Reads at " + level.name + ". " + level.explanation + (level.name == "LOCAL_ONE" ? "" : " Vector searches stay at LOCAL_ONE."));
        }), this);
        resultTitle = caption("Results");
        gtk_widget_add_css_class(resultTitle, "fact-caption");
        gtk_widget_set_hexpand(resultTitle, true);
        gtk_widget_set_margin_start(resultTitle, 8);
        gtk_box_append(GTK_BOX(tools), resultTitle);
        previous = button(tools, "Previous page",
            G_CALLBACK(+[](CqlView* self) { self->fetch(self->activeMode, PageMove::previous); }), this);
        next = button(tools, "Next page",
            G_CALLBACK(+[](CqlView* self) { self->fetch(self->activeMode, PageMove::next); }), this);
        copy = button(tools, "Copy CSV", G_CALLBACK(+[](CqlView* self) {
            gdk_clipboard_set_text(gtk_widget_get_clipboard(self->grid), self->gridOptions.projected(self->results.rows).csv().c_str());
        }), this);
        exportCsv = button(tools, "Export CSV", G_CALLBACK(+[](CqlView* self) { self->exportResults(false); }), this);
        exportJson = button(tools, "Export JSON", G_CALLBACK(+[](CqlView* self) { self->exportResults(true); }), this);
        chart = button(tools, "Chart", G_CALLBACK(+[](CqlView* self) {
            ResultChart::open(GTK_WINDOW(gtk_widget_get_root(self->grid)), self->gridOptions.projected(self->results.rows));
        }), this);
        gtk_widget_set_tooltip_text(chart, "Chart the rows on this page: bar, line, area, scatter, donut or a single number");
        gtk_widget_add_css_class(chart, "tool");
        cancel = button(tools, "Cancel", G_CALLBACK(+[](CqlView* self) { g_cancellable_cancel(self->operation); }), this);
        for (auto tool : {previous, next, copy, exportCsv, exportJson, cancel}) gtk_widget_add_css_class(tool, "tool");
        cancelButton = cancel;
        bindWorkspaceShortcuts(panel, run, cancel);
        StagedRowEdits::Host editHost;
        editHost.window = window;
        editHost.work = [this](const char* caption, std::function<void(GCancellable*)> background, std::function<void()> done) {
            work(caption, std::move(background), std::move(done), true);
        };
        editHost.idle = [this] { return !operation && session != nullptr; };
        editHost.say = [this](const std::string& text) { message(text); };
        editHost.engine = [this] { return editEngine(); };
        editHost.connection = [this] { return session ? session->engine + " · " + session->identity() : std::string(); };
        editHost.production = [this] { return productionConnection(); };
        editHost.showingRows = [this] { return activeMode == Mode::rows && !activeSource.empty() && activeSource == table(); };
        editHost.rows = [this]() -> const Result& { return results.rows; };
        editHost.grid = [this] { return gtk_widget_get_first_child(grid); };
        editHost.reload = [this](const std::string& text) {
            // After the apply's operation has finished: read the table's first page again, then say what was written.
            struct Reload { CqlView* view; std::string text; };
            g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, +[](gpointer data) -> gboolean {
                auto reload = static_cast<Reload*>(data);
                if (reload->view->operation) return G_SOURCE_CONTINUE;
                if (reload->view->activeMode == Mode::rows && !reload->view->activeSource.empty())
                    reload->view->fetch(Mode::rows, PageMove::first, reload->text);
                return G_SOURCE_REMOVE;
            }, new Reload{this, text}, +[](gpointer data) { delete static_cast<Reload*>(data); });
        };
        edits = std::make_unique<StagedRowEdits>(std::move(editHost));
        gtk_box_append(GTK_BOX(panel), edits->widget());
        grid = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_widget_set_vexpand(grid, true);
        gtk_box_append(GTK_BOX(panel), grid);
        status = caption("Enter a CQL connection URI, including its keyspace.");
        gtk_label_set_selectable(GTK_LABEL(status), true);
        gtk_label_set_wrap(GTK_LABEL(status), true);
        gtk_box_append(GTK_BOX(area), status);
        adoptNotice(status);
        g_signal_connect_swapped(address, "changed", G_CALLBACK(+[](CqlView* self) { self->controls(); }), this);
        g_signal_connect_swapped(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)), "changed",
            G_CALLBACK(+[](CqlView* self) { self->controls(); }), this);
        g_signal_connect_swapped(picker, "notify::selected", G_CALLBACK(+[](CqlView* self) {
            if (self->edits) self->edits->tableOpened(self->table().empty() ? std::nullopt : std::optional(self->table()));
            if (!self->operation && self->activeMode != Mode::query && !self->activeSource.empty()) {
                self->resetResults();
                self->message("Choose Browse rows or Columns and keys.");
            }
            self->controls();
        }), this);
        g_signal_connect_swapped(panel, "map", G_CALLBACK(+[](CqlView* self) { self->controls(); }), this);
        controls();
    }

    void show() { controls(); }
};
