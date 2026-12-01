#pragma once

#include "engine_page.hpp"
#include "engine_query.hpp"
#include "insight_window.hpp"
#include "search_window.hpp"
#include "plan_steps.hpp"
#include "result_chart.hpp"
#include "workspace_shortcut.hpp"

#include "sqlite_workspace.hpp"
#include "relational_grid.hpp"
#include "sql_language.hpp"

#include <gtk/gtk.h>

#include <functional>

class SqliteView : public EnginePage {
    struct Operation { std::function<void(GCancellable*)> work; std::function<void()> show; std::string error; };
    GtkWindow* window;
    GApplication* app;
    GtkWidget *identity{}, *status{}, *relationList{}, *editor{}, *grid{}, *title{};
    std::unique_ptr<EngineQueryLibrary> queries;
    GtkWidget *choose{}, *close{}, *refresh{}, *browse{}, *columns{}, *definition{}, *previous{}, *next{};
    GtkWidget *indexes{}, *foreignKeys{};
    GtkWidget *runQuery{}, *plan{}, *integrity{}, *space{}, *capabilities{}, *search{}, *cancel{}, *exportCsv{}, *exportJson{}, *chart{};
    std::unique_ptr<GCancellable, decltype(&g_object_unref)> operation{nullptr, g_object_unref};
    std::shared_ptr<const SqliteWorkspace> session;
    std::vector<SqliteWorkspace::Relation> relations;
    Result output;
    ResultGridOptions gridOptions;
    unsigned page = 0;
    bool paging = false, replacing = false;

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
        for (auto widget : {close, refresh, relationList, editor, integrity, space, capabilities, search}) gtk_widget_set_sensitive(widget, idle && loaded);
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
            gtk_list_box_unselect_all(GTK_LIST_BOX(relationList));
            gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)), "", 0);
            if (queries) queries->connect(path);
            showSchema(std::move(file->overview));
            announceConnected(path, session->name());
        });
    }

    void read(unsigned target, bool showStructure) {
        if (!session || !selected()) return;
        const auto relation = *selected();
        auto data = std::make_shared<Result>();
        work(showStructure ? "Reading columns…" : "Reading rows…",
            [current = session, relation, target, showStructure, data](GCancellable* cancel) {
                *data = showStructure ? current->structure(relation, cancel) : current->browse(relation, target, cancel);
            }, [this, data, relation, target, showStructure] {
                page = target;
                paging = !showStructure;
                const auto description = showStructure ? relation.name + " · Columns" :
                    relation.name + " · Page " + std::to_string(page + 1);
                showRows(std::move(*data), description);
                set(status, std::to_string(output.rows.size()) + (showStructure ? " columns" : " rows") +
                    (output.truncated ? " · More rows available" : ""));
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
        const auto table = std::ranges::find(relations, "ship\"ments", &SqliteWorkspace::Relation::name);
        if (table == relations.end()) return false;
        auto list = GTK_LIST_BOX(relationList);
        gtk_list_box_select_row(list, gtk_list_box_get_row_at_index(list, table - relations.begin()));
        if (!wait() || !paging || page != 0 || output.rows.size() != 100 || !output.isNull(0, 1) ||
            enabled(previous) || !enabled(next)) return false;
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
        grid = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_widget_set_vexpand(grid, true);
        gtk_box_append(GTK_BOX(grid), relationalGrid(output, &gridOptions));
        gtk_box_append(GTK_BOX(root), grid);
        g_signal_connect(relationList, "row-selected", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, gpointer data) {
            auto view = static_cast<SqliteView*>(data);
            if (!view->replacing && !view->operation) {
                view->paging = false;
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
