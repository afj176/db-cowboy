#pragma once

#include "engine_page.hpp"
#include "engine_query.hpp"
#include "insight_window.hpp"
#include "search_window.hpp"
#include "plan_steps.hpp"
#include "result_chart.hpp"
#include "workspace_shortcut.hpp"

#include "sqlite_workspace.hpp"
#include "sqlite_recent.hpp"
#include "relational_grid.hpp"
#include "engine_changes_view.hpp"
#include "sql_language.hpp"

#include <gtk/gtk.h>

#include <functional>
#include <mutex>

class SqliteView : public EnginePage {
    struct Operation { std::function<void(GCancellable*)> work; std::function<void()> show; std::string error; };
    GtkWindow* window;
    GApplication* app;
    GtkWidget *identity{}, *status{}, *relationList{}, *editor{}, *grid{}, *title{};
    std::unique_ptr<EngineQueryLibrary> queries;
    GtkWidget *choose{}, *close{}, *refresh{}, *browse{}, *columns{}, *definition{}, *previous{}, *next{};
    GtkWidget *indexes{}, *foreignKeys{};
    GtkWidget *runQuery{}, *plan{}, *integrity{}, *space{}, *capabilities{}, *search{}, *cancel{}, *exportCsv{}, *exportJson{}, *chart{};
    GtkWidget *jsonTool{}, *rtreeTool{}, *traitsTool{}, *logicTool{}, *recentButton{}, *recentList{};
    std::vector<SqliteRecent::RecentFile> recent;
    bool recentReadable = true;
    std::unique_ptr<GCancellable, decltype(&g_object_unref)> operation{nullptr, g_object_unref};
    std::shared_ptr<const SqliteWorkspace> session;
    std::vector<SqliteWorkspace::Relation> relations;
    Result output;
    ResultGridOptions gridOptions;
    unsigned page = 0;
    bool paging = false, replacing = false;
    // Reviewed row edits (README, SQLite row edits): off until turned on for the open table.
    std::unique_ptr<StagedRowEdits> edits;

    static GtkWidget* label(const std::string& text) {
        auto widget = gtk_label_new(text.c_str());
        gtk_label_set_xalign(GTK_LABEL(widget), 0);
        return widget;
    }

    static void set(GtkWidget* widget, const std::string& text) { gtk_label_set_text(GTK_LABEL(widget), text.c_str()); }

    GtkWidget* button(GtkWidget* row, const char* text, GCallback callback) {
        auto widget = gtk_button_new_with_label(text);
        gtk_box_append(GTK_BOX(row), widget);
        g_signal_connect_swapped(widget, "clicked", callback, this);
        return widget;
    }

    static GtkWidget* scroll(GtkWidget* view, bool expand) {
        auto widget = gtk_scrolled_window_new();
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(widget), view);
        gtk_widget_set_vexpand(widget, expand);
        return widget;
    }

    const SqliteWorkspace::Relation* selected() const {
        const auto row = gtk_list_box_get_selected_row(GTK_LIST_BOX(relationList));
        return row ? &relations.at(gtk_list_box_row_get_index(row)) : nullptr;
    }

    std::string queryText() const {
        GtkTextIter start, end;
        const auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
        gtk_text_buffer_get_bounds(buffer, &start, &end);
        std::unique_ptr<char, decltype(&g_free)> text(gtk_text_buffer_get_text(buffer, &start, &end, false), g_free);
        return text.get();
    }

    void controls() const {
        const bool idle = !operation, loaded = session != nullptr, relation = selected() != nullptr;
        gtk_widget_set_sensitive(choose, idle);
        for (auto widget : {close, refresh, relationList, editor, integrity, space, capabilities, search, jsonTool, rtreeTool, traitsTool, logicTool})
            gtk_widget_set_sensitive(widget, idle && loaded);
        gtk_widget_set_sensitive(recentButton, idle);
        if (queries) queries->setSensitive(idle && loaded);
        for (auto widget : {browse, columns, definition}) gtk_widget_set_sensitive(widget, idle && relation);
        for (auto widget : {indexes, foreignKeys}) gtk_widget_set_sensitive(widget, idle && relation && selected()->kind == "table");
        const bool canQuery = idle && loaded && !SQLLanguage::trim(queryText()).empty();
        for (auto widget : {runQuery, plan}) gtk_widget_set_sensitive(widget, canQuery);
        gtk_widget_set_sensitive(previous, idle && paging && page > 0);
        gtk_widget_set_sensitive(next, idle && paging && output.truncated);
        for (auto button : {exportCsv, exportJson}) gtk_widget_set_sensitive(button, idle && !output.columns.empty());
        gtk_widget_set_sensitive(chart, idle && !output.rows.empty());
        gtk_widget_set_visible(cancel, !idle);
        if (edits) edits->refresh();
    }

    // The engine for staged row edits, bound to the file open now.
    std::optional<StagedRowEdits::Engine> editEngine() const {
        if (!session) return std::nullopt;
        StagedRowEdits::Engine engine;
        engine.name = "SQLite";
        engine.castNote = "SQLite stores each value with its column's type affinity; SQL NULL stays NULL.";
        engine.describe = [current = session](const std::string& name, GCancellable* cancel) { return current->describe(name, cancel); };
        engine.capture = [current = session](const std::string& name, EngineChanges::Kind kind, const std::vector<EngineChanges::Cell>& key,
                                             GCancellable* cancel) { return current->capture(name, kind, key, cancel); };
        engine.statements = [](const EngineChanges::Table& table, const EngineChanges::Change& change) {
            return SqliteWorkspace::statements(table, change);
        };
        engine.apply = [current = session](const std::vector<EngineChanges::Change>& batch, GCancellable* cancel) { current->apply(batch, cancel); };
        return engine;
    }

    bool productionConnection() const {
        if (!saved || !connectionLibrary() || saved->activeConnection().empty()) return false;
        const auto item = connectionLibrary()->find(saved->activeConnection());
        return item && item->production;
    }

    void work(const char* message, std::function<void(GCancellable*)> background, std::function<void()> show) {
        if (operation) return;
        operation.reset(g_cancellable_new());
        controls();
        set(status, message);
        g_application_hold(app);
        auto task = g_task_new(pageRoot, operation.get(), +[](GObject*, GAsyncResult* result, gpointer data) {
            const auto view = static_cast<SqliteView*>(data);
            const auto state = static_cast<Operation*>(g_task_get_task_data(G_TASK(result)));
            const bool visible = view->pageShown;
            if (visible) {
                if (g_cancellable_is_cancelled(view->operation.get())) set(view->status, "SQLite operation stopped.");
                else if (!state->error.empty()) set(view->status, state->error);
                else state->show();
            }
            view->operation.reset();
            if (visible) view->controls();
            g_application_release(view->app);
        }, this);
        g_task_set_task_data(task, new Operation{std::move(background), std::move(show), {}}, +[](gpointer data) {
            delete static_cast<Operation*>(data);
        });
        g_task_run_in_thread(task, +[](GTask* task, gpointer, gpointer data, GCancellable* cancel) {
            const auto state = static_cast<Operation*>(data);
            try { if (!g_cancellable_is_cancelled(cancel)) state->work(cancel); }
            catch (const std::exception& error) { state->error = error.what(); }
            g_task_return_boolean(task, true);
        });
        g_object_unref(task);
    }

    void showRows(Result value, const std::string& caption) {
        set(title, caption);
        if (auto previous = gtk_widget_get_first_child(grid)) gtk_box_remove(GTK_BOX(grid), previous);
        if (value.columns != output.columns) gridOptions = {};
        output = std::move(value);
        gtk_box_append(GTK_BOX(grid), relationalGrid(output, &gridOptions));
        if (auto relation = selected(); relation && session)
            announceObject({session->name(), relation->name, relation->kind == "view" ? "View" : "Table", caption});
        else announceObject({});
    }

    void showSchema(SqliteWorkspace::Overview overview) {
        replacing = true;
        const auto prior = selected() ? selected()->name : "";
        while (auto child = gtk_widget_get_first_child(relationList)) gtk_list_box_remove(GTK_LIST_BOX(relationList), child);
        relations = std::move(overview.relations);
        if (queries) {
            queries->catalog.clear();
            for (const auto& relation : relations) queries->catalog.push_back({relation.name, relation.name, relation.kind == "view" ? "View" : "Table"});
        }
        for (size_t i = 0; i < relations.size(); ++i) {
            auto item = label(relations[i].name + " · " + relations[i].kind);
            gtk_label_set_ellipsize(GTK_LABEL(item), PANGO_ELLIPSIZE_END);
            gtk_list_box_append(GTK_LIST_BOX(relationList), item);
            if (relations[i].name == prior)
                gtk_list_box_select_row(GTK_LIST_BOX(relationList), gtk_list_box_get_row_at_index(GTK_LIST_BOX(relationList), i));
        }
        replacing = false;
        paging = false;
        showRows({}, "Results");
        set(identity, session->name() + " · SQLite " + overview.version + " · " + overview.journal);
        set(status, std::to_string(relations.size()) + " tables and views · " + std::to_string(overview.bytes) + " bytes");
    }

    void openPath(const std::string& path) {
        struct Opened { std::shared_ptr<const SqliteWorkspace> workspace; SqliteWorkspace::Overview overview; };
        auto file = std::make_shared<Opened>();
        work("Reading SQLite file…", [file, path](GCancellable* cancel) {
            file->workspace = std::make_shared<const SqliteWorkspace>(path);
            file->overview = file->workspace->discover(cancel);
        }, [this, file, path] {
            session = std::move(file->workspace);
            if (edits) edits->connectionChanged();
            gtk_list_box_unselect_all(GTK_LIST_BOX(relationList));
            gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)), "", 0);
            if (queries) queries->connect(path);
            showSchema(std::move(file->overview));
            announceConnected(path, session->name());
            remember(std::filesystem::absolute(path).string(), static_cast<long long>(file->overview.bytes));
        });
    }

    // Recent files (README, SQLite recent files): kept in local settings only, newest first, with size and when opened.
    void loadRecent() {
        const auto settings = connectionLibrary() ? connectionLibrary()->settings() : nullptr;
        if (!settings) return;
        try {
            if (const auto text = settings->settingsText(SqliteRecent::file)) recent = SqliteRecent::fromJson(*text);
        } catch (const std::exception&) {
            recent.clear();
            recentReadable = false;  // left as it is, never replaced by a shorter list
        }
    }

    void remember(const std::string& path, long long bytes) {
        recent = SqliteRecent::add(recent, path, bytes, g_get_real_time());
        keepRecent();
    }

    void keepRecent() {
        const auto settings = connectionLibrary() ? connectionLibrary()->settings() : nullptr;
        if (!settings || !recentReadable) return;
        try { settings->saveSettingsText(SqliteRecent::file, SqliteRecent::toJson(recent)); }
        catch (const std::exception&) { set(status, gtk_label_get_text(GTK_LABEL(status)) + std::string(" · Recent files are kept for this session only.")); }
    }

    // Fills the Recent files popover each time it opens, so "today" and saved names stay current.
    void showRecent() {
        while (auto child = gtk_widget_get_first_child(recentList)) gtk_box_remove(GTK_BOX(recentList), child);
        const auto now = g_get_real_time();
        for (const auto& file : recent) {
            std::string savedName;
            if (connectionLibrary())
                for (const auto& item : connectionLibrary()->forEngine("sqlite")) if (item.address == file.path) { savedName = item.name; break; }
            std::error_code error;
            const bool exists = std::filesystem::is_regular_file(file.path, error);
            auto item = gtk_button_new_with_label((SqliteRecent::label(file, now, savedName) + (exists ? "" : " · missing")).c_str());
            gtk_widget_add_css_class(item, "flat");
            gtk_label_set_xalign(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(item))), 0);
            gtk_widget_set_tooltip_text(item, file.path.c_str());
            gtk_widget_set_sensitive(item, exists && !operation);
            g_object_set_data_full(G_OBJECT(item), "recent-path", g_strdup(file.path.c_str()), g_free);
            g_signal_connect(item, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                auto view = static_cast<SqliteView*>(data);
                gtk_menu_button_popdown(GTK_MENU_BUTTON(view->recentButton));
                view->connectAddress(static_cast<const char*>(g_object_get_data(G_OBJECT(button), "recent-path")));
            }), this);
            gtk_box_append(GTK_BOX(recentList), item);
        }
        if (recent.empty()) {
            auto empty = label("No recent files yet");
            gtk_widget_add_css_class(empty, "dim-label");
            gtk_box_append(GTK_BOX(recentList), empty);
            return;
        }
        auto clear = gtk_button_new_with_label("Clear recent files");
        gtk_widget_add_css_class(clear, "flat");
        g_signal_connect(clear, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto view = static_cast<SqliteView*>(data);
            view->recent.clear();
            view->keepRecent();
            gtk_menu_button_popdown(GTK_MENU_BUTTON(view->recentButton));
        }), this);
        gtk_box_append(GTK_BOX(recentList), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
        gtk_box_append(GTK_BOX(recentList), clear);
    }

    // Selects a table or view in the sidebar from a figure, closing the window it was picked in.
    void openRelation(const std::shared_ptr<InsightWindow::State>& state, const std::string& name) {
        const auto match = std::ranges::find(relations, name, &SqliteWorkspace::Relation::name);
        if (match == relations.end()) return;
        gtk_window_destroy(GTK_WINDOW(state->window));
        auto list = GTK_LIST_BOX(relationList);
        gtk_list_box_select_row(list, gtk_list_box_get_row_at_index(list, static_cast<int>(match - relations.begin())));
    }

    static GtkWidget* picker(const char* name, int width) {
        auto widget = gtk_drop_down_new(G_LIST_MODEL(gtk_string_list_new(nullptr)), nullptr);
        gtk_accessible_update_property(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1);
        gtk_widget_set_tooltip_text(widget, name);
        gtk_widget_set_size_request(widget, width, -1);
        return widget;
    }

    static void fill(GtkWidget* dropDown, const std::vector<std::string>& items, guint selected) {
        auto list = gtk_string_list_new(nullptr);
        for (const auto& item : items) gtk_string_list_append(list, item.c_str());
        gtk_drop_down_set_model(GTK_DROP_DOWN(dropDown), G_LIST_MODEL(list));
        g_object_unref(list);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(dropDown), items.empty() ? GTK_INVALID_LIST_POSITION : selected);
    }

    // What the JSON window asks for and what its last read found; the worker thread reads it under the lock.
    struct JsonRequest {
        std::mutex lock;
        std::string table, column;
        long long position = 0;
        bool more = false, filling = false;
        std::vector<SqliteJson::Column> columns;
        GtkWidget *picker{}, *previous{}, *next{};
        std::weak_ptr<InsightWindow::State> window;
        SqliteView* view{};
    };

    struct RtreeRequest {
        std::mutex lock;
        std::string table;
        int x = 0, y = 1;
        bool filling = false;
        std::vector<std::string> tables;
        std::vector<std::pair<int, int>> pairs;
        std::vector<std::string> pairLabels;
        GtkWidget *tablePicker{}, *axesPicker{};
        std::weak_ptr<InsightWindow::State> window;
    };

public:
    // JSON columns (README, SQLite JSON): one value of a JSON column as a tree; clicking a node copies its ->> expression.
    std::shared_ptr<InsightWindow::State> openJson() {
        if (!session) return nullptr;
        auto request = std::make_shared<JsonRequest>();
        request->view = this;
        auto tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        request->picker = picker("SQLite JSON column", 280);
        request->previous = gtk_button_new_with_label("Previous value");
        request->next = gtk_button_new_with_label("Next value");
        for (auto widget : {request->picker, request->previous, request->next}) gtk_box_append(GTK_BOX(tools), widget);
        auto state = InsightWindow::open(window, "SQLite JSON", session->name() + " · JSON columns",
            [request, current = session](GCancellable* cancel) {
                std::string table, column;
                long long position;
                {
                    std::lock_guard guard(request->lock);
                    table = request->table; column = request->column; position = request->position;
                }
                auto reading = current->json(table, column, position, cancel);
                if (!reading.chosen) {
                    const auto first = std::ranges::find_if(reading.columns, SqliteJson::isJson);
                    if (first != reading.columns.end()) reading = current->json(first->table, first->name, 0, cancel);
                }
                std::lock_guard guard(request->lock);
                request->columns.clear();
                for (const auto& c : reading.columns) if (SqliteJson::isJson(c)) request->columns.push_back(c);
                request->table = reading.chosen ? reading.chosen->table : "";
                request->column = reading.chosen ? reading.chosen->name : "";
                request->position = reading.position;
                request->more = reading.moreValues;
                return SqliteJson::report(reading);
            },
            [this, request](const std::shared_ptr<InsightWindow::State>&, const std::string& path) {
                std::lock_guard guard(request->lock);
                if (request->column.empty()) return;
                const auto expression = SqliteJson::extract(request->column, path);
                gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(window)), expression.c_str());
                set(status, "Copied " + expression);
            }, tools);
        request->window = state;
        state->after = [request](const std::shared_ptr<InsightWindow::State>&) {
            std::vector<std::string> labels;
            guint selected = 0;
            bool previous, next;
            {
                std::lock_guard guard(request->lock);
                for (size_t i = 0; i < request->columns.size(); ++i) {
                    labels.push_back(request->columns[i].label());
                    if (request->columns[i].table == request->table && request->columns[i].name == request->column) selected = static_cast<guint>(i);
                }
                previous = !request->column.empty() && request->position > 0;
                next = !request->column.empty() && request->more;
            }
            request->filling = true;
            fill(request->picker, labels, selected);
            request->filling = false;
            gtk_widget_set_sensitive(request->previous, previous);
            gtk_widget_set_sensitive(request->next, next);
            if (request->view) set(request->view->status, std::to_string(labels.size()) + " JSON columns");
        };
        gtk_widget_set_sensitive(request->previous, false);
        gtk_widget_set_sensitive(request->next, false);
        auto holder = new std::shared_ptr<JsonRequest>(request);
        g_object_set_data_full(G_OBJECT(state->window), "sqlite-json-request", holder, +[](gpointer data) {
            auto held = static_cast<std::shared_ptr<JsonRequest>*>(data);
            (*held)->view = nullptr;
            delete held;
        });
        g_signal_connect(request->picker, "notify::selected", G_CALLBACK(+[](GtkDropDown* dropDown, GParamSpec*, gpointer data) {
            auto request = static_cast<JsonRequest*>(data);
            if (request->filling) return;
            const auto index = gtk_drop_down_get_selected(dropDown);
            auto state = request->window.lock();
            if (!state || state->pending) return;
            {
                std::lock_guard guard(request->lock);
                if (index >= request->columns.size()) return;
                request->table = request->columns[index].table;
                request->column = request->columns[index].name;
                request->position = 0;
            }
            InsightWindow::read(state);
        }), request.get());
        for (auto [button, step] : {std::pair{request->previous, -1}, std::pair{request->next, 1}}) {
            g_object_set_data(G_OBJECT(button), "json-step", GINT_TO_POINTER(step));
            g_signal_connect(button, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                auto request = static_cast<JsonRequest*>(data);
                auto state = request->window.lock();
                if (!state || state->pending) return;
                {
                    std::lock_guard guard(request->lock);
                    request->position = std::max(0LL, request->position + GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "json-step")));
                }
                InsightWindow::read(state);
            }), request.get());
        }
        return state;
    }

    // R*Tree (README, SQLite R*Tree): entries drawn as boxes on two dimensions.
    std::shared_ptr<InsightWindow::State> openRtree() {
        if (!session) return nullptr;
        auto request = std::make_shared<RtreeRequest>();
        auto tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        request->tablePicker = picker("SQLite R*Tree table", 240);
        request->axesPicker = picker("R*Tree dimensions drawn", 300);
        gtk_box_append(GTK_BOX(tools), request->tablePicker);
        gtk_box_append(GTK_BOX(tools), request->axesPicker);
        auto state = InsightWindow::open(window, "SQLite R*Tree", session->name() + " · R*Tree tables",
            [request, current = session](GCancellable* cancel) {
                std::string table;
                int x, y;
                {
                    std::lock_guard guard(request->lock);
                    table = request->table; x = request->x; y = request->y;
                }
                const auto reading = current->rtree(table, x, y, cancel);
                std::lock_guard guard(request->lock);
                request->tables.clear();
                for (const auto& t : reading.tables) request->tables.push_back(t.name);
                request->table = reading.chosen ? reading.chosen->name : "";
                request->x = reading.x;
                request->y = reading.y;
                request->pairs.clear();
                request->pairLabels.clear();
                if (reading.chosen) {
                    const auto& d = reading.chosen->dimensions;
                    for (int i = 0; i < static_cast<int>(d.size()); ++i)
                        for (int j = i + 1; j < static_cast<int>(d.size()); ++j) {
                            request->pairs.emplace_back(i, j);
                            request->pairLabels.push_back(d[i].first + "–" + d[i].second + " across, " + d[j].first + "–" + d[j].second + " up");
                        }
                }
                return SqliteRtree::report(reading);
            }, {}, tools, 340);
        request->window = state;
        state->after = [request, this](const std::shared_ptr<InsightWindow::State>& current) {
            std::vector<std::string> tables, pairs;
            guint table = 0, pair = 0;
            {
                std::lock_guard guard(request->lock);
                tables = request->tables;
                pairs = request->pairLabels;
                if (const auto at = std::ranges::find(tables, request->table); at != tables.end()) table = static_cast<guint>(at - tables.begin());
                const std::pair<int, int> drawn{std::min(request->x, request->y), std::max(request->x, request->y)};
                if (const auto at = std::ranges::find(request->pairs, drawn); at != request->pairs.end()) pair = static_cast<guint>(at - request->pairs.begin());
            }
            request->filling = true;
            fill(request->tablePicker, tables, table);
            fill(request->axesPicker, pairs, pair);
            request->filling = false;
            gtk_widget_set_sensitive(request->axesPicker, pairs.size() > 1);
            if (current->window && pageShown) {
                const auto& facts = current->report.facts;
                const auto compiled = std::ranges::find(facts, std::string("R*Tree in this build"), &ServerFact::name);
                set(status, tables.empty() ? "No R*Tree tables in this file." :
                    compiled != facts.end() && compiled->value == "No" ? "This SQLite build has no R*Tree module." : "R*Tree entries drawn");
            }
        };
        auto holder = new std::shared_ptr<RtreeRequest>(request);
        g_object_set_data_full(G_OBJECT(state->window), "sqlite-rtree-request", holder, +[](gpointer data) {
            delete static_cast<std::shared_ptr<RtreeRequest>*>(data);
        });
        g_signal_connect(request->tablePicker, "notify::selected", G_CALLBACK(+[](GtkDropDown* dropDown, GParamSpec*, gpointer data) {
            auto request = static_cast<RtreeRequest*>(data);
            if (request->filling) return;
            auto state = request->window.lock();
            if (!state || state->pending) return;
            {
                std::lock_guard guard(request->lock);
                const auto index = gtk_drop_down_get_selected(dropDown);
                if (index >= request->tables.size()) return;
                request->table = request->tables[index];
                request->x = 0;
                request->y = 1;
            }
            InsightWindow::read(state);
        }), request.get());
        g_signal_connect(request->axesPicker, "notify::selected", G_CALLBACK(+[](GtkDropDown* dropDown, GParamSpec*, gpointer data) {
            auto request = static_cast<RtreeRequest*>(data);
            if (request->filling) return;
            auto state = request->window.lock();
            if (!state || state->pending) return;
            {
                std::lock_guard guard(request->lock);
                const auto index = gtk_drop_down_get_selected(dropDown);
                if (index >= request->pairs.size()) return;
                std::tie(request->x, request->y) = request->pairs[index];
            }
            InsightWindow::read(state);
        }), request.get());
        return state;
    }

    // Table traits (README, SQLite table traits): badges per table and each index's selectivity from sqlite_stat1.
    std::shared_ptr<InsightWindow::State> openTraits() {
        if (!session) return nullptr;
        auto state = InsightWindow::open(window, "SQLite table traits", session->name() + " · table traits and index selectivity",
            [current = session](GCancellable* cancel) { return SqliteTraits::report(current->traits(cancel)); },
            [this](const std::shared_ptr<InsightWindow::State>& state, const std::string& table) { openRelation(state, table); });
        state->after = [this](const std::shared_ptr<InsightWindow::State>& current) {
            if (!current->window || !pageShown) return;
            const auto& facts = current->report.facts;
            const auto tables = std::ranges::find(facts, std::string("Tables"), &ServerFact::name);
            const auto stats = std::ranges::find(facts, std::string("Index statistics"), &ServerFact::name);
            if (tables != facts.end() && stats != facts.end()) set(status, tables->value + " tables · " + stats->value);
        };
        return state;
    }

    // Triggers and views (README, SQLite triggers and views).
    std::shared_ptr<InsightWindow::State> openLogic() {
        if (!session) return nullptr;
        auto state = InsightWindow::open(window, "SQLite triggers and views", session->name() + " · triggers and views",
            [current = session](GCancellable* cancel) { return SqliteTriggers::report(current->triggersAndViews(cancel)); },
            [this](const std::shared_ptr<InsightWindow::State>& state, const std::string& name) { openRelation(state, name); });
        state->after = [this](const std::shared_ptr<InsightWindow::State>& current) {
            if (!current->window || !pageShown) return;
            const auto& facts = current->report.facts;
            const auto triggers = std::ranges::find(facts, std::string("Triggers"), &ServerFact::name);
            const auto views = std::ranges::find(facts, std::string("Views"), &ServerFact::name);
            if (triggers != facts.end() && views != facts.end()) set(status, triggers->value + " triggers · " + views->value + " views");
        };
        return state;
    }

private:

    void read(unsigned target, bool showStructure, std::string after = {}) {
        if (!session || !selected()) return;
        const auto relation = *selected();
        auto data = std::make_shared<Result>();
        work(showStructure ? "Reading columns…" : "Reading rows…",
            [current = session, relation, target, showStructure, data](GCancellable* cancel) {
                *data = showStructure ? current->structure(relation, cancel) : current->browse(relation, target, cancel);
            }, [this, data, relation, target, showStructure, after] {
                page = target;
                paging = !showStructure;
                const auto description = showStructure ? relation.name + " · Columns" :
                    relation.name + " · Page " + std::to_string(page + 1);
                showRows(std::move(*data), description);
                set(status, after.empty() ? std::to_string(output.rows.size()) + (showStructure ? " columns" : " rows") +
                    (output.truncated ? " · More rows available" : "") : after);
            });
    }

    void query(bool explain) {
        if (!session) return;
        auto data = std::make_shared<Result>();
        const auto source = queryText();
        const auto started = g_get_monotonic_time();
        work(explain ? "Planning SQLite query…" : "Running SQLite query…",
            [current = session, sql = source, explain, data](GCancellable* cancel) {
                *data = current->query(sql, explain, cancel);
            }, [this, data, explain, source, started] {
                paging = false;
                if (!explain && queries) queries->record(source, "", data->rows.size(), (g_get_monotonic_time() - started) / 1000);
                showRows(std::move(*data), explain ? "SQLite query plan" : "SQLite query results");
                set(status, std::to_string(output.rows.size()) + " rows" + (output.truncated ? " · Preview limited" : ""));
                if (explain) {
                    const auto steps = PlanSteps::sqlite(output);
                    if (!steps.empty()) {
                        if (auto previous = gtk_widget_get_first_child(grid)) gtk_box_remove(GTK_BOX(grid), previous);
                        gtk_box_append(GTK_BOX(grid), PlanSteps::widget(steps, PlanSteps::summary(steps)));
                        const bool scans = std::ranges::any_of(steps, &PlanStep::fullScan);
                        set(status, "Plan with " + std::to_string(steps.size()) + " steps" + (scans ? " · includes a full table scan" : ""));
                    }
                }
            });
    }

    void metadata(bool indexTerms) {
        if (!session || !selected() || selected()->kind != "table") return;
        const auto relation = *selected();
        auto data = std::make_shared<Result>();
        work(indexTerms ? "Reading indexes…" : "Reading foreign keys…",
            [current = session, relation, indexTerms, data](GCancellable* cancel) {
                *data = indexTerms ? current->indexes(relation, cancel) : current->foreignKeys(relation, cancel);
            }, [this, data, relation, indexTerms] {
                paging = false;
                showRows(std::move(*data), relation.name + (indexTerms ? " · Indexes" : " · Foreign keys"));
                const auto message = output.rows.empty() ?
                    (indexTerms ? "No indexes defined for this table." : "No foreign keys defined for this table.") :
                    std::to_string(output.rows.size()) + (indexTerms ? " index terms" : " column mappings") +
                    (output.truncated ? " · Preview limited" : "");
                set(status, message);
            });
    }

    void checkIntegrity() {
        if (!session) return;
        auto data = std::make_shared<Result>();
        work("Checking SQLite file integrity…",
            [current = session, data](GCancellable* cancel) { *data = current->checkIntegrity(cancel); },
            [this, data] {
                paging = false;
                page = 0;
                showRows(std::move(*data), "SQLite file integrity");
                if (output.rows == std::vector<std::vector<std::string>>{{"ok"}})
                    set(status, "SQLite reported no integrity errors.");
                else
                    set(status, "SQLite reported integrity errors · " + std::to_string(output.rows.size()) + " messages shown" +
                        (output.truncated ? " · Check stopped at the report limit." : ""));
            });
    }

    void selectFile() {
        auto dialog = gtk_file_dialog_new();
        gtk_file_dialog_set_title(dialog, "Open SQLite file");
        gtk_file_dialog_open(dialog, window, nullptr, +[](GObject* source, GAsyncResult* result, gpointer data) {
            auto host = G_OBJECT(data);
            auto view = static_cast<SqliteView*>(g_object_get_data(host, "sqlite-workspace"));
            auto file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, nullptr);
            if (file) {
                std::unique_ptr<char, decltype(&g_free)> path(g_file_get_path(file), g_free);
                if (view && view->pageShown) {
                    if (path) view->openPath(path.get());
                    else set(view->status, "Choose a SQLite file on this computer.");
                }
                g_object_unref(file);
            }
            g_object_unref(host);
        }, g_object_ref(pageRoot));
        g_object_unref(dialog);
    }

    void exportResults(bool json) {
        if (!session) return;
        struct Destination { GObject* parent; std::string bytes; std::shared_ptr<const SqliteWorkspace> source; };
        auto visible = gridOptions.projected(output);
        auto context = new Destination{G_OBJECT(g_object_ref(pageRoot)), json ? visible.json() : visible.csv(), session};
        auto dialog = gtk_file_dialog_new();
        gtk_file_dialog_set_initial_name(dialog, json ? "sqlite-results.json" : "sqlite-results.csv");
        gtk_file_dialog_save(dialog, window, nullptr, +[](GObject* source, GAsyncResult* result, gpointer data) {
            std::unique_ptr<Destination> context(static_cast<Destination*>(data));
            auto current = static_cast<SqliteView*>(g_object_get_data(context->parent, "sqlite-workspace"));
            auto file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, nullptr);
            if (file && current && current->pageShown) {
                const std::unique_ptr<char, decltype(&g_free)> path(g_file_get_path(file), g_free);
                const bool protectedTarget = path && (context->source->protectsExportDestination(path.get()) ||
                    (current->session && current->session != context->source && current->session->protectsExportDestination(path.get())));
                if (protectedTarget) set(current->status, "Choose a separate file for the export.");
                else {
                    const bool saved = g_file_replace_contents(file, context->bytes.data(), context->bytes.size(), nullptr, false,
                        G_FILE_CREATE_NONE, nullptr, nullptr, nullptr);
                    set(current->status, saved ? "Results exported." : "Could not save the results.");
                }
            }
            if (file) g_object_unref(file);
            g_object_unref(context->parent);
        }, context);
        g_object_unref(dialog);
    }

public:
    // Home's "Open a SQLite file".
    void chooseFile() {
        if (!operation) selectFile();
    }

    SqliteView(GtkWindow* window, GApplication* app, EngineConnectionLibrary* library = nullptr)
        : EnginePage(library), window(window), app(app) {}

    // Leaving the page keeps the open file, as closing the old window did; a running read is stopped first.
    bool requestClose() {
        if (!operation) return true;
        g_cancellable_cancel(operation.get());
        return false;
    }

    void connectAddress(const std::string& path) {
        if (operation) return;
        openPath(path);
    }

    bool verifyLiveWorkspace(const auto& awaitOperation, const char* path, const char* faultyPath) {
        if (!g_path_is_absolute(path) || !faultyPath || !g_path_is_absolute(faultyPath)) return false;
        const auto wait = [&] { return awaitOperation([&] { return static_cast<bool>(operation); }); };
        const auto click = [](GtkWidget* widget) { g_signal_emit_by_name(widget, "clicked"); };
        const auto enabled = [](GtkWidget* widget) { return gtk_widget_is_sensitive(widget); };
        openPath(path);
        if (!wait() || !session || relations.size() != 4 || !enabled(integrity)) return false;
        // The JSON, R*Tree, traits and triggers-and-views windows read the fixture; the file is remembered as recent.
        const auto fact = [](const InsightReport& report, const char* name) {
            const auto found = std::ranges::find(report.facts, std::string(name), &ServerFact::name);
            return found == report.facts.end() ? std::string() : found->value;
        };
        for (auto [opener, name, value] : {std::tuple{&SqliteView::openJson, "JSON columns", "0"}, std::tuple{&SqliteView::openRtree, "R*Tree tables", "0"},
                std::tuple{&SqliteView::openTraits, "Index statistics", "ANALYZE hasn't run on this file"}, std::tuple{&SqliteView::openLogic, "Views", "1"}}) {
            auto insight = (this->*opener)();
            if (!insight || !awaitOperation([&] { return static_cast<bool>(insight->pending); }) || fact(insight->report, name) != value) {
                g_printerr("SQLite %s window read wrongly.\n", name);
                return false;
            }
            gtk_window_destroy(GTK_WINDOW(insight->window));
        }
        if (recent.empty() || recent.front().path != std::filesystem::absolute(path).string() || recent.front().bytes <= 0) return false;
        if (const auto settings = connectionLibrary() ? connectionLibrary()->settings() : nullptr) {
            const auto saved = settings->settingsText(SqliteRecent::file);
            if (!saved || SqliteRecent::fromJson(*saved).front() != recent.front()) return false;
        }
        const auto table = std::ranges::find(relations, "ship\"ments", &SqliteWorkspace::Relation::name);
        if (table == relations.end()) return false;
        auto list = GTK_LIST_BOX(relationList);
        gtk_list_box_select_row(list, gtk_list_box_get_row_at_index(list, table - relations.begin()));
        if (!wait() || !paging || page != 0 || output.rows.size() != 100 || !output.isNull(0, 1) ||
            enabled(previous) || !enabled(next)) return false;
        // Row edits: off on the open table, on and off again without staging anything (README, SQLite row edits).
        if (!edits->verifyToggle(wait, "ship\"ments", [this] { return std::string(gtk_label_get_text(GTK_LABEL(status))); })) {
            g_printerr("SQLite row edit toggle regression.\n");
            return false;
        }
        const auto resultView = [&] {
            auto content = gtk_widget_get_first_child(grid);
            auto scroll = gtk_widget_get_last_child(content);
            return GTK_COLUMN_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroll)));
        };
        const auto dataColumn = [&] {
            return std::unique_ptr<GtkColumnViewColumn, decltype(&g_object_unref)>(
                GTK_COLUMN_VIEW_COLUMN(g_list_model_get_item(gtk_column_view_get_columns(resultView()), 1)), g_object_unref);
        };
        gtk_column_view_column_set_fixed_width(dataColumn().get(), 235);
        gtk_selection_model_select_item(gtk_column_view_get_model(resultView()), 0, false);
        click(next);
        if (!wait() || page != 1 || output.rows.size() != 21 || output.rows.front().front() != "101" ||
            output.rows.back().front() != "121" || !enabled(previous) || enabled(next)) return false;
        if (gtk_column_view_column_get_fixed_width(dataColumn().get()) != 235 ||
            gtk_selection_model_is_selected(gtk_column_view_get_model(resultView()), 0)) return false;
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)), " \t\n", -1);
        if (enabled(runQuery) || enabled(plan) || !enabled(previous)) return false;
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)), "DELETE FROM \"ship\"\"ments\"", -1);
        click(runQuery);
        if (!wait() || page != 1 || !enabled(previous) || output.rows.empty() || output.rows.front().front() != "101" ||
            std::string_view(gtk_label_get_text(GTK_LABEL(status))).find("read-only") == std::string_view::npos) return false;
        constexpr auto raw = R"JSON({"n":9007199254740993,"n":1.00e+999})JSON";
        const auto inspectQuery = std::string("SELECT '") + raw + "' AS payload";
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)), inspectQuery.c_str(), -1);
        click(runQuery);
        if (!wait() || output.rows != std::vector<std::vector<std::string>>{{raw}} ||
            gtk_column_view_column_get_fixed_width(dataColumn().get()) != 155) return false;
        const auto findCell = [raw](const auto& visit, GtkWidget* widget) -> GtkWidget* {
            if (GTK_IS_LABEL(widget) && g_strcmp0(gtk_label_get_text(GTK_LABEL(widget)), raw) == 0) return widget;
            for (auto child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child))
                if (auto found = visit(visit, child)) return found;
            return nullptr;
        };
        GtkWidget* cell = nullptr;
        if (!awaitOperation([&] { return (cell = findCell(findCell, grid)) == nullptr; })) return false;
        auto menu = gtk_label_get_extra_menu(GTK_LABEL(cell));
        if (!menu || g_menu_model_get_n_items(menu) != 3) return false;
        const std::unique_ptr<GVariant, decltype(&g_variant_unref)> copyTarget(
            g_menu_model_get_item_attribute_value(menu, 1, G_MENU_ATTRIBUTE_TARGET, G_VARIANT_TYPE("(tt)")), g_variant_unref);
        if (!copyTarget || !gtk_widget_activate_action_variant(cell, "result-cell.copy", copyTarget.get())) return false;
        auto provider = gdk_clipboard_get_content(gtk_widget_get_clipboard(cell));
        GValue copied = G_VALUE_INIT;
        g_value_init(&copied, G_TYPE_STRING);
        const bool copiedRaw = provider && gdk_content_provider_get_value(provider, &copied, nullptr) &&
            g_strcmp0(g_value_get_string(&copied), raw) == 0;
        g_value_unset(&copied);
        if (!copiedRaw) return false;
        auto controllers = gtk_widget_observe_controllers(cell);
        gboolean opened = false;
        for (guint index = 0; index < g_list_model_get_n_items(controllers) && !opened; ++index) {
            auto controller = g_list_model_get_item(controllers, index);
            if (GTK_IS_EVENT_CONTROLLER_KEY(controller))
                g_signal_emit_by_name(controller, "key-pressed", GDK_KEY_Return, 0u, GdkModifierType{}, &opened);
            g_object_unref(controller);
        }
        g_object_unref(controllers);
        if (!opened) return false;
        const auto windows = gtk_window_get_toplevels();
        bool inspected = false;
        for (guint index = 0; index < g_list_model_get_n_items(windows); ++index) {
            auto inspector = GTK_WINDOW(g_list_model_get_item(windows, index));
            if (gtk_window_get_transient_for(inspector) == window && g_strcmp0(gtk_window_get_title(inspector), "Cell value") == 0) {
                auto body = gtk_window_get_child(inspector);
                auto tabs = gtk_widget_get_next_sibling(gtk_widget_get_first_child(body));
                if (GTK_IS_NOTEBOOK(tabs) && gtk_notebook_get_n_pages(GTK_NOTEBOOK(tabs)) == 2) {
                    const auto previewText = [tabs](int page) {
                        auto scroll = gtk_notebook_get_nth_page(GTK_NOTEBOOK(tabs), page);
                        auto view = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroll));
                        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
                        GtkTextIter begin, end;
                        gtk_text_buffer_get_bounds(buffer, &begin, &end);
                        return std::unique_ptr<char, decltype(&g_free)>(gtk_text_buffer_get_text(buffer, &begin, &end, false), g_free);
                    };
                    inspected = g_strcmp0(previewText(0).get(), raw) == 0 &&
                        g_strcmp0(previewText(1).get(), "{\n  \"n\": 9007199254740993,\n  \"n\": 1.00e+999\n}") == 0;
                }
                gtk_window_destroy(inspector);
                g_object_unref(inspector);
                break;
            }
            g_object_unref(inspector);
        }
        if (!inspected) return false;
        click(integrity);
        if (!wait() || output.rows != std::vector<std::vector<std::string>>{{"ok"}} || enabled(previous) || enabled(next))
            return false;
        const auto healthy = session;
        openPath(faultyPath);
        if (!wait() || !session || session == healthy || selected() || !queryText().empty()) return false;
        click(integrity);
        if (!wait() || output.rows.size() != 20 || !output.truncated || enabled(previous) || enabled(next) ||
            std::string_view(gtk_label_get_text(GTK_LABEL(status))).find("report limit") == std::string_view::npos) return false;
        click(close);
        return !session && relations.empty() && output.rows.empty() && !enabled(integrity);
    }

    void show() {
        // Connection controls; the shell shows them from the sidebar's connection menu.
        identity = label("No file open");
        auto connection = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        choose = button(connection, "Open SQLite file…", G_CALLBACK(+[](SqliteView* view) { view->selectFile(); }));
        gtk_widget_add_css_class(choose, "suggested-action");
        close = button(connection, "Close file", G_CALLBACK(+[](SqliteView* view) {
            view->session.reset();
            if (view->edits) view->edits->connectionChanged();
            view->replacing = true;
            while (auto child = gtk_widget_get_first_child(view->relationList))
                gtk_list_box_remove(GTK_LIST_BOX(view->relationList), child);
            view->relations.clear();
            view->replacing = view->paging = false;
            gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view->editor)), "", 0);
            if (view->queries) view->queries->connect("");
            view->showRows({}, "Results");
            set(view->identity, "No file open");
            set(view->status, "Open a local SQLite database file.");
            view->announceDisconnected();
            view->controls();
        }));
        recentButton = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(recentButton), "Recent files");
        gtk_widget_set_tooltip_text(recentButton, "SQLite files opened recently. You can also drop a file on the window to open it.");
        gtk_accessible_update_property(GTK_ACCESSIBLE(recentButton), GTK_ACCESSIBLE_PROPERTY_LABEL, "Recent SQLite files", -1);
        recentList = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        auto recentPopover = gtk_popover_new();
        gtk_popover_set_child(GTK_POPOVER(recentPopover), recentList);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(recentButton), recentPopover);
        g_signal_connect_swapped(recentPopover, "show", G_CALLBACK(+[](SqliteView* view) { view->showRecent(); }), this);
        gtk_box_append(GTK_BOX(connection), recentButton);
        loadRecent();
        cancel = button(connection, "Cancel", G_CALLBACK(+[](SqliteView* view) {
            if (view->operation) g_cancellable_cancel(view->operation.get());
        }));
        cancelButton = cancel;
        auto area = connectionArea(identity, connection);
        attachSavedConnections("sqlite", {SqliteWorkspace::splitPassword, SqliteWorkspace::withPassword, SqliteWorkspace::signsIn},
            [this](const std::string& path) { connectAddress(path); }, [] { return std::string(); }, connection);
        status = label("Open a local SQLite database file.");
        gtk_label_set_wrap(GTK_LABEL(status), true);
        gtk_box_append(GTK_BOX(area), status);
        adoptNotice(status);

        // Sidebar: tables and views, then schema tools.
        auto explorer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_add_css_class(explorer, "sidebar-objects");
        gtk_box_append(GTK_BOX(explorer), capsLabel("Tables and views"));
        relationList = gtk_list_box_new();
        gtk_widget_add_css_class(relationList, "object-list");
        gtk_box_append(GTK_BOX(explorer), scroll(relationList, true));
        auto schemaTools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        gtk_widget_add_css_class(schemaTools, "sidebar-tools");
        refresh = button(schemaTools, "Refresh schema", G_CALLBACK(+[](SqliteView* view) {
            if (!view->session) return;
            auto info = std::make_shared<SqliteWorkspace::Overview>();
            view->work("Refreshing SQLite schema…", [session = view->session, info](GCancellable* cancel) {
                *info = session->discover(cancel);
            }, [view, info] { view->showSchema(std::move(*info)); });
        }));
        integrity = button(schemaTools, "Check integrity", G_CALLBACK(+[](SqliteView* view) { view->checkIntegrity(); }));
        space = button(schemaTools, "Space", G_CALLBACK(+[](SqliteView* view) {
            if (!view->session) return;
            InsightWindow::open(view->window, "SQLite space", view->session->name() + " · where the space goes",
                [current = view->session](GCancellable* cancel) { return SqliteSpace::report(current->space(cancel)); },
                [view](const std::shared_ptr<InsightWindow::State>& state, const std::string& table) {
                    // A table's tile opens that table.
                    const auto match = std::ranges::find(view->relations, table, &SqliteWorkspace::Relation::name);
                    if (match == view->relations.end()) return;
                    gtk_window_destroy(GTK_WINDOW(state->window));
                    auto list = GTK_LIST_BOX(view->relationList);
                    gtk_list_box_select_row(list, gtk_list_box_get_row_at_index(list, static_cast<int>(match - view->relations.begin())));
                });
        }));
        gtk_widget_set_tooltip_text(space, "A treemap of every table and index by the pages it uses, and the free pages a VACUUM would give back");
        capabilities = button(schemaTools, "Capabilities", G_CALLBACK(+[](SqliteView* view) {
            if (!view->session) return;
            InsightWindow::open(view->window, "SQLite capabilities", view->session->name() + " · what this build and file can do",
                [current = view->session](GCancellable* cancel) { return SqliteCapabilities::report(current->capabilities(cancel), current->name()); });
        }));
        gtk_widget_set_tooltip_text(capabilities, "The SQLite version, the features compiled in, the file's settings and virtual tables, and the quick and foreign-key checks");
        // Full-text search (README, SQLite search): an FTS5 table, a MATCH query, bm25 ranking and marked snippets.
        search = button(schemaTools, "Search", G_CALLBACK(+[](SqliteView* view) {
            if (!view->session) return;
            SearchWindow::open(view->window, "SQLite search", view->session->name() + " · full-text search", "Full-text table",
                "words, \"a phrase\", prefix*, a OR b",
                [current = view->session](GCancellable* cancel, const std::string& target, const std::string& text, bool run, std::vector<std::string>& targets) {
                    const auto reading = current->searchTables(cancel);
                    for (const auto& table : reading.tables) if (table.module == "fts5") targets.push_back(table.name);
                    const auto chosen = std::ranges::find(targets, target) != targets.end() ? target : targets.empty() ? "" : targets.front();
                    if (run && !chosen.empty()) {
                        const auto found = current->fullText(chosen, text, SearchHits::defaultLimit, cancel);
                        return SqliteSearch::report(reading, &found, "");
                    }
                    return SqliteSearch::report(reading, nullptr, "");
                });
        }));
        gtk_widget_set_tooltip_text(search, "FTS5 tables with their tokenizer, and a full-text search ranked by bm25 with the matches marked");
        for (auto tool : {refresh, integrity, space, capabilities, search}) gtk_widget_add_css_class(tool, "flat");
        gtk_box_append(GTK_BOX(explorer), schemaTools);
        auto fileTools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        gtk_widget_add_css_class(fileTools, "sidebar-tools");
        jsonTool = button(fileTools, "JSON", G_CALLBACK(+[](SqliteView* view) { view->openJson(); }));
        gtk_widget_set_tooltip_text(jsonTool, "Columns that hold JSON, found with json_valid over a sample, and one value drawn as a tree with each node's ->> path");
        rtreeTool = button(fileTools, "R*Tree", G_CALLBACK(+[](SqliteView* view) { view->openRtree(); }));
        gtk_widget_set_tooltip_text(rtreeTool, "R*Tree tables with their entries drawn as boxes, so coverage and overlap show");
        traitsTool = button(fileTools, "Traits", G_CALLBACK(+[](SqliteView* view) { view->openTraits(); }));
        gtk_widget_set_tooltip_text(traitsTool, "STRICT, WITHOUT ROWID, AUTOINCREMENT and generated columns for each table, and each index's selectivity from sqlite_stat1");
        logicTool = button(fileTools, "Triggers and views", G_CALLBACK(+[](SqliteView* view) { view->openLogic(); }));
        gtk_widget_set_tooltip_text(logicTool, "Each trigger's timing, event and body, and each view's definition and the tables it reads");
        for (auto tool : {jsonTool, rtreeTool, traitsTool, logicTool}) gtk_widget_add_css_class(tool, "flat");
        gtk_box_append(GTK_BOX(explorer), fileTools);
        sidebarRoot = explorer;

        // Content: Rows / Columns / Indexes / Foreign keys, the SQL editor, then results.
        auto root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        gtk_widget_add_css_class(root, "engine-content");
        auto tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
        browse = button(tools, "Rows", G_CALLBACK(+[](SqliteView* view) { view->read(0, false); }));
        columns = button(tools, "Columns", G_CALLBACK(+[](SqliteView* view) { view->read(0, true); }));
        indexes = button(tools, "Indexes", G_CALLBACK(+[](SqliteView* view) { view->metadata(true); }));
        foreignKeys = button(tools, "Foreign keys", G_CALLBACK(+[](SqliteView* view) { view->metadata(false); }));
        auto viewRow = toolbarRow(segmented(tools), {});
        definition = button(viewRow, "Copy definition", G_CALLBACK(+[](SqliteView* view) {
            if (auto relation = view->selected()) {
                gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(view->window)), relation->definition.c_str());
                set(view->status, "Definition copied.");
            }
        }));
        gtk_widget_add_css_class(definition, "tool");
        gtk_box_append(GTK_BOX(root), viewRow);
        auto queryCaption = label("SQLite query");
        gtk_widget_add_css_class(queryCaption, "fact-caption");
        gtk_box_append(GTK_BOX(root), queryCaption);
        editor = gtk_text_view_new();
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(editor), true);
        gtk_widget_add_css_class(editor, "sql-editor");
        auto editorScroll = scroll(editor, false);
        gtk_widget_add_css_class(editorScroll, "editor-frame");
        gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(editorScroll), 74);
        gtk_box_append(GTK_BOX(root), editorScroll);
        auto execution = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        runQuery = button(execution, "Run", G_CALLBACK(+[](SqliteView* view) { view->query(false); }));
        gtk_widget_add_css_class(runQuery, "suggested-action");
        plan = button(execution, "Explain plan", G_CALLBACK(+[](SqliteView* view) { view->query(true); }));
        gtk_widget_add_css_class(plan, "tool");
        queries = std::make_unique<EngineQueryLibrary>(connectionLibrary(), "sqlite", editor, QueryLanguage::sqlite,
            [this] { if (gtk_widget_is_sensitive(runQuery)) query(false); });
        queries->report = [this](const std::string& message) { set(status, message); };
        gtk_box_append(GTK_BOX(root), queries->widget());
        title = label("Results");
        gtk_widget_add_css_class(title, "fact-caption");
        gtk_widget_set_hexpand(title, true);
        gtk_widget_set_margin_start(title, 8);
        gtk_box_append(GTK_BOX(execution), title);
        previous = button(execution, "Previous page", G_CALLBACK(+[](SqliteView* view) { view->read(view->page - 1, false); }));
        next = button(execution, "Next page", G_CALLBACK(+[](SqliteView* view) { view->read(view->page + 1, false); }));
        exportCsv = button(execution, "Export CSV", G_CALLBACK(+[](SqliteView* view) { view->exportResults(false); }));
        exportJson = button(execution, "Export JSON", G_CALLBACK(+[](SqliteView* view) { view->exportResults(true); }));
        chart = button(execution, "Chart", G_CALLBACK(+[](SqliteView* view) {
            ResultChart::open(GTK_WINDOW(view->window), view->gridOptions.projected(view->output));
        }));
        gtk_widget_set_tooltip_text(chart, "Chart the rows on this page: bar, line, area, scatter, donut or a single number");
        gtk_widget_add_css_class(chart, "tool");
        for (auto tool : {previous, next, exportCsv, exportJson}) gtk_widget_add_css_class(tool, "tool");
        gtk_box_append(GTK_BOX(root), execution);
        StagedRowEdits::Host editHost;
        editHost.window = window;
        editHost.work = [this](const char* caption, std::function<void(GCancellable*)> background, std::function<void()> done) {
            work(caption, std::move(background), std::move(done));
        };
        editHost.idle = [this] { return !operation && session != nullptr; };
        editHost.say = [this](const std::string& message) { set(status, message); };
        editHost.engine = [this] { return editEngine(); };
        editHost.connection = [this] { return session ? "SQLite · " + session->file() : std::string(); };
        editHost.production = [this] { return productionConnection(); };
        editHost.showingRows = [this] { return paging && selected() != nullptr; };
        editHost.rows = [this]() -> const Result& { return output; };
        editHost.grid = [this] { return gtk_widget_get_first_child(grid); };
        editHost.reload = [this](const std::string& message) {
            // After the apply's operation has finished: read the page again, then say what was committed.
            struct Reload { SqliteView* view; std::string message; };
            g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, +[](gpointer data) -> gboolean {
                auto reload = static_cast<Reload*>(data);
                if (reload->view->operation) return G_SOURCE_CONTINUE;
                if (reload->view->paging) reload->view->read(reload->view->page, false, reload->message);
                return G_SOURCE_REMOVE;
            }, new Reload{this, message}, +[](gpointer data) { delete static_cast<Reload*>(data); });
        };
        edits = std::make_unique<StagedRowEdits>(std::move(editHost));
        gtk_box_append(GTK_BOX(root), edits->widget());
        grid = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_widget_set_vexpand(grid, true);
        gtk_box_append(GTK_BOX(grid), relationalGrid(output, &gridOptions));
        gtk_box_append(GTK_BOX(root), grid);
        g_signal_connect(relationList, "row-selected", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, gpointer data) {
            auto view = static_cast<SqliteView*>(data);
            if (!view->replacing && !view->operation) {
                view->paging = false;
                const auto index = row ? gtk_list_box_row_get_index(row) : -1;
                view->edits->tableOpened(index >= 0 && static_cast<size_t>(index) < view->relations.size() ?
                    std::optional(view->relations[index].name) : std::nullopt);
                view->showRows({}, "Results");
                view->controls();
                if (row) view->read(0, false);
            }
        }), this);
        g_signal_connect_swapped(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)), "changed",
            G_CALLBACK(+[](SqliteView* view) { view->controls(); }), this);
        pageRoot = root;
        bindWorkspaceShortcuts(root, runQuery, cancel);
        controls();
    }
};
