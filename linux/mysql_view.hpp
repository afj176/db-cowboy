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

#include "mysql_workspace.hpp"
#include "mysql_extras_view.hpp"
#include "relational_grid.hpp"
#include "engine_changes_view.hpp"

#include <functional>

class MySqlView : public EnginePage {
    struct Task { std::function<void(GCancellable*)> work; std::function<void()> show; std::string error; };
    GtkWindow* window;
    GApplication* app;
    GtkWidget *address{}, *identity{}, *notice{}, *list{}, *editor{}, *table{}, *heading{};
    std::unique_ptr<EngineQueryLibrary> queries;
    GtkWidget *comparisonPanel{}, *pairPicker{}, *comparisonNote{}, *comparisonTable{};
    GtkWidget *connect{}, *disconnect{}, *refresh{}, *rows{}, *columns{}, *history{}, *run{}, *plan{}, *digests{}, *previous{}, *next{}, *copy{}, *cancel{};
    GtkWidget *exportCsv{}, *exportJson{}, *chart{};
    GtkWidget *indexes{}, *foreignKeys{};
    std::unique_ptr<GCancellable, decltype(&g_object_unref)> operation{nullptr, g_object_unref};
    std::shared_ptr<const MySqlWorkspace> session;
    std::vector<MySqlWorkspace::Relation> relations;
    Result result;
    ResultGridOptions gridOptions;
    Result difference;
    ResultGridOptions comparisonOptions;
    std::vector<MySqlWorkspace::VersionPair> historyPairs;
    unsigned page = 0;
    bool paging = false, updating = false;
    // Reviewed row edits (README, MySQL and MariaDB row edits): off until turned on for the open table.
    std::unique_ptr<StagedRowEdits> edits;
    std::string engineName = "MySQL";

    static GtkWidget* label(const char* value) {
        auto widget = gtk_label_new(value);
        gtk_label_set_xalign(GTK_LABEL(widget), 0);
        return widget;
    }
    static void set(GtkWidget* widget, const std::string& text) { gtk_label_set_text(GTK_LABEL(widget), text.c_str()); }
    static const char* text(GtkWidget* widget) { return gtk_editable_get_text(GTK_EDITABLE(widget)); }

    GtkWidget* button(GtkWidget* row, const char* caption, GCallback callback) {
        auto widget = gtk_button_new_with_label(caption);
        gtk_box_append(GTK_BOX(row), widget);
        g_signal_connect_swapped(widget, "clicked", callback, this);
        return widget;
    }

    static GtkWidget* scroll(GtkWidget* view, bool fill, int minimum = 0) {
        auto widget = gtk_scrolled_window_new();
        gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(widget), minimum);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(widget), view);
        gtk_widget_set_vexpand(widget, fill);
        return widget;
    }

    int selection() const {
        const auto row = gtk_list_box_get_selected_row(GTK_LIST_BOX(list));
        return row ? gtk_list_box_row_get_index(row) : -1;
    }

    std::string sql() const {
        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
        GtkTextIter start, end;
        gtk_text_buffer_get_bounds(buffer, &start, &end);
        std::unique_ptr<char, decltype(&g_free)> content(gtk_text_buffer_get_text(buffer, &start, &end, false), g_free);
        return content.get();
    }

    void controls() const {
        const bool idle = !operation, connected = session != nullptr, selected = selection() >= 0;
        gtk_widget_set_sensitive(address, idle);
        gtk_button_set_label(GTK_BUTTON(connect), connected ? "Switch connection" : "Connect");
        gtk_widget_set_sensitive(connect, idle && *text(address));
        for (auto widget : {disconnect, refresh, list, editor, digests}) gtk_widget_set_sensitive(widget, idle && connected);
        if (queries) queries->setSensitive(idle && connected);
        gtk_widget_set_sensitive(pairPicker, idle && !historyPairs.empty());
        for (auto widget : {rows, columns}) gtk_widget_set_sensitive(widget, idle && connected && selected);
        const bool hasTableMetadata = connected && selected && relations.at(selection()).hasTableMetadata();
        for (auto widget : {indexes, foreignKeys}) gtk_widget_set_sensitive(widget, idle && hasTableMetadata);
        const bool versioned = connected && selected && static_cast<size_t>(selection()) < relations.size() &&
            relations[selection()].hasVersionHistory();
        gtk_widget_set_visible(history, versioned);
        gtk_widget_set_sensitive(history, idle && versioned);
        const bool canQuery = idle && connected && !SQLLanguage::trim(sql()).empty();
        for (auto widget : {run, plan}) gtk_widget_set_sensitive(widget, canQuery);
        gtk_widget_set_sensitive(previous, idle && selected && paging && page > 0);
        gtk_widget_set_sensitive(next, idle && selected && paging && result.truncated);
        for (auto button : {copy, exportCsv, exportJson}) gtk_widget_set_sensitive(button, idle && !result.columns.empty());
        gtk_widget_set_sensitive(chart, idle && !result.rows.empty());
        gtk_widget_set_visible(cancel, !idle);
        if (edits) edits->refresh();
    }

    // The engine for staged row edits, bound to the session open now.
    std::optional<StagedRowEdits::Engine> editEngine() const {
        if (!session) return std::nullopt;
        StagedRowEdits::Engine engine;
        engine.name = engineName;
        engine.castNote = "Values are cast and validated by " + engineName + "; binary columns take hex digits.";
        engine.describe = [current = session](const std::string& name, GCancellable* cancel) { return current->describe(name, cancel); };
        engine.capture = [current = session](const std::string& name, EngineChanges::Kind kind, const std::vector<EngineChanges::Cell>& key,
                                             GCancellable* cancel) { return current->capture(name, kind, key, cancel); };
        engine.statements = [current = session](const EngineChanges::Table& table, const EngineChanges::Change& change) {
            return current->statements(table, change);
        };
        engine.apply = [current = session](const std::vector<EngineChanges::Change>& batch, GCancellable* cancel) { current->apply(batch, cancel); };
        return engine;
    }

    bool productionConnection() const {
        if (!saved || !connectionLibrary() || saved->activeConnection().empty()) return false;
        const auto item = connectionLibrary()->find(saved->activeConnection());
        return item && item->production;
    }

    void work(const char* caption, std::function<void(GCancellable*)> background, std::function<void()> show) {
        if (operation) return;
        operation.reset(g_cancellable_new());
        controls();
        set(notice, caption);
        g_application_hold(app);
        auto task = g_task_new(pageRoot, operation.get(), +[](GObject*, GAsyncResult* result, gpointer data) {
            const auto view = static_cast<MySqlView*>(data);
            const auto state = static_cast<Task*>(g_task_get_task_data(G_TASK(result)));
            const bool visible = view->pageShown;
            if (visible) {
                if (g_cancellable_is_cancelled(view->operation.get())) set(view->notice, "SQL operation stopped.");
                else if (!state->error.empty()) set(view->notice, state->error);
                else state->show();
            }
            view->operation.reset();
            if (visible) view->controls();
            g_application_release(view->app);
        }, this);
        g_task_set_task_data(task, new Task{std::move(background), std::move(show), {}}, +[](gpointer data) {
            delete static_cast<Task*>(data);
        });
        g_task_run_in_thread(task, +[](GTask* task, gpointer, gpointer data, GCancellable* cancel) {
            const auto state = static_cast<Task*>(data);
            try { if (!g_cancellable_is_cancelled(cancel)) state->work(cancel); }
            catch (const std::exception& error) { state->error = error.what(); }
            g_task_return_boolean(task, true);
        });
        g_object_unref(task);
    }

    void showResult(Result values, const std::string& title) {
        historyPairs.clear();
        gtk_widget_set_visible(comparisonPanel, false);
        gtk_drop_down_set_model(GTK_DROP_DOWN(pairPicker), nullptr);
        if (auto previous = gtk_widget_get_first_child(comparisonTable)) gtk_box_remove(GTK_BOX(comparisonTable), previous);
        difference = {};
        comparisonOptions = {};
        if (auto previous = gtk_widget_get_first_child(table)) gtk_box_remove(GTK_BOX(table), previous);
        if (values.columns != result.columns) gridOptions = {};
        result = std::move(values);
        set(heading, title);
        const auto chosen = selection();
        if (session && chosen >= 0 && static_cast<size_t>(chosen) < relations.size()) {
            const auto& relation = relations[chosen];
            announceObject({session->identity(), relation.name, relation.kind == "VIEW" ? "View" : "Table", title});
        } else announceObject({});
        gtk_box_append(GTK_BOX(table), relationalGrid(result, &gridOptions));
    }

    void exportResults(bool json) {
        const auto visible = gridOptions.projected(result);
        struct Destination { GObject* parent; std::string bytes; };
        auto context = new Destination{G_OBJECT(g_object_ref(pageRoot)), json ? visible.json() : visible.csv()};
        auto dialog = gtk_file_dialog_new();
        gtk_file_dialog_set_initial_name(dialog, json ? "mysql-results.json" : "mysql-results.csv");
        gtk_file_dialog_save(dialog, window, nullptr, +[](GObject* source, GAsyncResult* task, gpointer data) {
            std::unique_ptr<Destination> context(static_cast<Destination*>(data));
            auto view = static_cast<MySqlView*>(g_object_get_data(context->parent, "mysql-workspace"));
            auto file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), task, nullptr);
            if (file && view && view->pageShown) {
                const bool saved = g_file_replace_contents(file, context->bytes.data(), context->bytes.size(), nullptr,
                    false, G_FILE_CREATE_NONE, nullptr, nullptr, nullptr);
                set(view->notice, saved ? "Results exported." : "Could not save the results.");
            }
            if (file) g_object_unref(file);
            g_object_unref(context->parent);
        }, context);
        g_object_unref(dialog);
    }

    void showSchema(MySqlWorkspace::Overview overview) {
        const auto prior = selection() >= 0 ? relations.at(selection()).name : "";
        updating = true;
        while (auto child = gtk_widget_get_first_child(list)) gtk_list_box_remove(GTK_LIST_BOX(list), child);
        relations = std::move(overview.relations);
        if (queries) {
            queries->catalog.clear();
            for (const auto& relation : relations) queries->catalog.push_back({relation.name, relation.name, relation.kind == "VIEW" ? "View" : "Table"});
        }
        for (size_t index = 0; index < relations.size(); ++index) {
            const auto& relation = relations[index];
            auto item = label((relation.name + " · " + relation.kind).c_str());
            gtk_label_set_ellipsize(GTK_LABEL(item), PANGO_ELLIPSIZE_END);
            gtk_list_box_append(GTK_LIST_BOX(list), item);
            if (relation.name == prior)
                gtk_list_box_select_row(GTK_LIST_BOX(list), gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), index));
        }
        updating = false;
        paging = false;
        showResult({}, "Results");
        set(identity, session ? overview.engine + " · " + session->identity() : "Disconnected");
        set(notice, session ? std::to_string(relations.size()) + " tables and views · " + overview.version :
            "Enter a MySQL or MariaDB connection URI.");
    }

    void open() {
        struct Opened { std::shared_ptr<const MySqlWorkspace> workspace; MySqlWorkspace::Overview overview; };
        auto data = std::make_shared<Opened>();
        const auto endpoint = std::string(text(address));
        work("Opening connection…", [data, endpoint](GCancellable* cancel) {
            data->workspace = std::make_shared<const MySqlWorkspace>(endpoint);
            data->overview = data->workspace->discover(cancel);
        }, [this, data, endpoint] {
            session = std::move(data->workspace);
            engineName = data->overview.engine;
            if (edits) edits->connectionChanged();
            gtk_editable_set_text(GTK_EDITABLE(address), "");
            gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)), "", 0);
            gtk_list_box_unselect_all(GTK_LIST_BOX(list));
            const auto engine = data->overview.engine;
            if (queries) queries->connect(session->identity());
            showSchema(std::move(data->overview));
            announceConnected(endpoint, engine + " · " + session->identity());
        });
    }

    void browse(unsigned target, bool structure, std::string message = {}) {
        if (!session || selection() < 0) return;
        auto data = std::make_shared<Result>();
        auto relation = relations.at(selection());
        work(structure ? "Reading column definitions…" : "Reading table rows…",
            [current = session, relation, target, structure, data](GCancellable* cancel) {
                *data = structure ? current->structure(relation, cancel) : current->browse(relation, target, cancel);
            }, [this, data, relation, structure, target, message] {
                page = target;
                paging = !structure;
                showResult(std::move(*data), structure ? relation.name + " · Columns" :
                    relation.name + " · Page " + std::to_string(page + 1));
                set(notice, message.empty() ? std::to_string(result.rows.size()) + (structure ? " columns" : " rows") +
                    (result.truncated ? " · Preview limited" : "") : message);
            });
    }

    void metadata(bool indexTerms) {
        if (!session || selection() < 0) return;
        const auto relation = relations.at(selection());
        if (!relation.hasTableMetadata()) return;
        auto data = std::make_shared<Result>();
        work(indexTerms ? "Reading indexes…" : "Reading foreign keys…",
            [current = session, relation, indexTerms, data](GCancellable* cancel) {
                *data = indexTerms ? current->indexes(relation, cancel) : current->foreignKeys(relation, cancel);
            }, [this, data, relation, indexTerms] {
                paging = false;
                showResult(std::move(*data), relation.name + (indexTerms ? " · Indexes" : " · Foreign keys"));
                const auto message = result.rows.empty() ?
                    (indexTerms ? "No indexes are visible for this table." : "No foreign keys are visible for this table.") :
                    std::to_string(result.rows.size()) + (indexTerms ? " index terms" : " column mappings") +
                    (result.truncated ? " · Preview limited" : "");
                set(notice, message);
            });
    }

    void query(bool explain) {
        if (!session) return;
        auto data = std::make_shared<Result>();
        const auto source = sql();
        const auto started = g_get_monotonic_time();
        work(explain ? "Planning query…" : "Running query…", [current = session, source, explain, data](GCancellable* cancel) {
            *data = current->query(source, explain, cancel);
        }, [this, data, explain, source, started] {
            paging = false;
            if (!explain && queries) queries->record(source, "", data->rows.size(), (g_get_monotonic_time() - started) / 1000);
            showResult(std::move(*data), explain ? "Query plan" : "Query results");
            set(notice, std::to_string(result.rows.size()) + " rows" + (result.truncated ? " · Preview limited" : ""));
            if (explain && !result.rows.empty() && !result.rows.front().empty()) {
                const auto steps = PlanSteps::mySql(result.rows.front().front());
                if (!steps.empty()) {
                    if (auto previous = gtk_widget_get_first_child(table)) gtk_box_remove(GTK_BOX(table), previous);
                    gtk_box_append(GTK_BOX(table), PlanSteps::widget(steps, PlanSteps::summary(steps)));
                    const bool scans = std::ranges::any_of(steps, &PlanStep::fullScan);
                    set(notice, "Plan with " + std::to_string(steps.size()) + " steps" + (scans ? " · includes a full table scan" : ""));
                }
            }
        });
    }

    void versionHistory() {
        const auto index = selection();
        if (!session || index < 0 || static_cast<size_t>(index) >= relations.size() || !relations[index].hasVersionHistory()) return;
        const auto relation = relations[index];
        auto data = std::make_shared<MySqlWorkspace::History>();
        work("Reading row versions…", [current = session, relation, data](GCancellable* cancel) {
            *data = current->versionHistory(relation, cancel);
        }, [this, data, name = relation.name] {
            paging = false;
            showResult(std::move(data->preview), name + " · Version history");
            historyPairs = std::move(data->pairs);
            auto choices = gtk_string_list_new(nullptr);
            const auto start = result.columns.size() - 2;
            for (const auto& pair : historyPairs) {
                const auto choice = "Version " + std::to_string(pair.older + 1) + " → " + std::to_string(pair.newer + 1) +
                    " · " + result.rows[pair.newer][start];
                gtk_string_list_append(choices, choice.c_str());
            }
            gtk_drop_down_set_model(GTK_DROP_DOWN(pairPicker), G_LIST_MODEL(choices));
            g_object_unref(choices);
            gtk_widget_set_visible(pairPicker, !historyPairs.empty());
            gtk_widget_set_visible(comparisonTable, !historyPairs.empty());
            gtk_widget_set_visible(comparisonPanel, true);
            if (historyPairs.empty()) set(comparisonNote, "No adjacent versions of the same row in this preview.");
            else showDifference();
            set(notice, "Showing " + std::to_string(result.rows.size()) + " row versions" +
                (result.truncated ? " · Preview limited" : ""));
        });
    }

    void showDifference() {
        const auto selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(pairPicker));
        if (selected >= historyPairs.size()) return;
        if (auto previous = gtk_widget_get_first_child(comparisonTable)) gtk_box_remove(GTK_BOX(comparisonTable), previous);
        difference = MySqlWorkspace::History::difference(result, historyPairs[selected]);
        set(comparisonNote, difference.rows.empty() ? "No data columns changed." : "");
        gtk_box_append(GTK_BOX(comparisonTable), relationalGrid(difference, &comparisonOptions));
    }

    void statementDigests() {
        if (!session) return;
        auto data = std::make_shared<Result>();
        work("Reading statement digests…", [current = session, data](GCancellable* cancel) {
            *data = current->statementDigests(cancel);
        }, [this, data] {
            paging = false;
            showResult(std::move(*data), "Statement digests by total time");
            if (result.rows.empty()) set(notice, "No statement digests have been collected for this database.");
            else set(notice, "Showing " + std::to_string(result.rows.size()) + " statement digests" +
                (result.truncated ? " · Preview limited" : ""));
        });
    }

public:
    bool verifyRejectedSwitch(const auto& awaitOperation) {
        auto current = std::make_shared<const MySqlWorkspace>("mysql://cowboy@127.0.0.1/fixture");
        session = current;
        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
        gtk_text_buffer_set_text(buffer, "SELECT 42", -1);
        gtk_editable_set_text(GTK_EDITABLE(address), "mysql://127.0.0.1:0/");
        if (!gtk_widget_get_sensitive(connect) || g_strcmp0(gtk_button_get_label(GTK_BUTTON(connect)), "Switch connection") != 0)
            return false;
        gtk_window_set_focus(window, nullptr);
        open();
        if (!awaitOperation([this] { return operation != nullptr; })) return false;
        GtkTextIter start, end;
        gtk_text_buffer_get_bounds(buffer, &start, &end);
        std::unique_ptr<char, decltype(&g_free)> sql(gtk_text_buffer_get_text(buffer, &start, &end, false), g_free);
        const bool retained = session == current && std::string_view(sql.get()) == "SELECT 42" &&
            g_str_has_prefix(gtk_label_get_text(GTK_LABEL(notice)), "Enter a mysql://");
        g_signal_emit_by_name(disconnect, "clicked");
        return retained;
    }

    bool verifyLiveWorkspace(const auto& awaitOperation, const char* fixture, bool mariaDB) {
        const auto pattern = mariaDB
            ? R"(\Amariadb://cowboy_reader:cowboy-mysql-fixture@127\.0\.0\.1:[0-9]+/cowboy_fixture\z)"
            : R"(\Amysql://cowboy_digest_reader:cowboy-mysql-fixture@127\.0\.0\.1:[0-9]+/cowboy_fixture\z)";
        if (!g_regex_match_simple(pattern, fixture, G_REGEX_DEFAULT, G_REGEX_MATCH_DEFAULT)) return false;
        const auto wait = [&] { return awaitOperation([this] { return operation != nullptr; }); };
        const auto click = [&](GtkWidget* control) {
            if (!gtk_widget_get_sensitive(control)) return false;
            g_signal_emit_by_name(control, "clicked");
            return wait();
        };
        const auto select = [&](std::string_view name) {
            auto relation = std::ranges::find(relations, name, &MySqlWorkspace::Relation::name);
            if (relation == relations.end()) return false;
            gtk_list_box_select_row(GTK_LIST_BOX(list), gtk_list_box_get_row_at_index(
                GTK_LIST_BOX(list), std::distance(relations.begin(), relation)));
            return wait();
        };
        const auto headingIs = [&](const char* title) { return g_strcmp0(gtk_label_get_text(GTK_LABEL(heading)), title) == 0; };

        gtk_editable_set_text(GTK_EDITABLE(address), fixture);
        if (!click(connect) || !session || !select("shipments") || !headingIs("shipments · Page 1") ||
            result.rows.size() != 100 || gtk_widget_get_sensitive(previous) || !click(next) ||
            !headingIs("shipments · Page 2") || result.rows.size() != 21 ||
            result.rows.front().front() != "101" || result.rows.back().front() != "121" ||
            !gtk_widget_get_sensitive(previous) || gtk_widget_get_sensitive(next)) return false;
        // Row edits: off on the open table, on and off again without staging anything (README, MySQL row edits).
        if (!edits->verifyToggle(wait, "shipments", [this] { return std::string(gtk_label_get_text(GTK_LABEL(notice))); })) {
            g_printerr("MySQL row edit toggle regression.\n");
            return false;
        }

        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
        gtk_text_buffer_set_text(buffer, "UPDATE shipments SET note = 'blocked'", -1);
        if (!click(run) || !g_str_has_prefix(gtk_label_get_text(GTK_LABEL(notice)), "Run one read-only") ||
            !headingIs("shipments · Page 2") || result.rows.size() != 21 || result.rows.front().front() != "101") return false;
        gtk_text_buffer_set_text(buffer, "SELECT note FROM shipments WHERE id = 0", -1);
        if (!click(run) || !result.rows.empty() || result.columns != std::vector<std::string>{"note"} ||
            !gtk_widget_get_sensitive(exportCsv) || !gtk_widget_get_sensitive(exportJson) || !click(copy)) return false;
        auto provider = gdk_clipboard_get_content(gtk_widget_get_clipboard(copy));
        GValue csv = G_VALUE_INIT;
        g_value_init(&csv, G_TYPE_STRING);
        const bool copiedHeader = provider && gdk_content_provider_get_value(provider, &csv, nullptr) &&
            g_strcmp0(g_value_get_string(&csv), "\"note\"\r\n") == 0;
        g_value_unset(&csv);
        if (!copiedHeader) return false;
        if (!click(indexes) || !headingIs("shipments · Indexes")) return false;
        const auto indexName = std::ranges::find(result.columns, "Key_name");
        if (indexName == result.columns.end() ||
            std::ranges::count_if(result.rows, [column = indexName - result.columns.begin()](const auto& entry) {
                return entry[column] == "shipment_prefix";
            }) != 2) return false;

        if (!select("lane`notes") || !click(foreignKeys) || !headingIs("lane`notes · Foreign keys") ||
            result.rows.size() != 2 || result.columns.size() < 3 ||
            result.rows[0][2] != "zone" || result.rows[1][2] != "code" ||
            !select("outbound") || !headingIs("outbound · Page 1") ||
            gtk_widget_get_sensitive(indexes) || gtk_widget_get_sensitive(foreignKeys)) return false;

        if (mariaDB) {
            if (!select("temporal`orders") || !gtk_widget_get_visible(history) || !click(history) ||
                !headingIs("temporal`orders · Version history") || result.rows.size() != 3 ||
                !gtk_widget_get_visible(comparisonPanel) || difference.rows.size() != 3 || difference.columns.size() != 4 ||
                difference.rows[0][1] != "Before update" || difference.rows[0][2] != "After update" ||
                difference.rows[1][3] != "Changed beyond this preview" ||
                !difference.isNull(2, 1) || difference.isNull(2, 2) || difference.rows[2][2] != "NULL") return false;
        } else {
            if (!click(digests) || !headingIs("Statement digests by total time") ||
                !std::ranges::any_of(result.rows, [](const auto& entry) {
                    return entry.front().find("shipments") != std::string::npos && entry.front().find('?') != std::string::npos;
                })) return false;
        }
        // The extras windows (README, MySQL and MariaDB extras) open, read and show their first section.
        const auto readIn = [&](const std::shared_ptr<InsightWindow::State>& state) {
            return awaitOperation([&] { return state->pending != nullptr; }) && !state->report.sections.empty();
        };
        const auto opened = [&](const std::shared_ptr<InsightWindow::State>& state, const char* section) {
            const bool read = readIn(state) && state->report.sections.front().title == section;
            gtk_window_destroy(GTK_WINDOW(state->window));
            return read;
        };
        if (!opened(MySqlExtrasView::openHistograms(window, session), "Buckets") ||
            !opened(MySqlExtrasView::openReplication(window, session), "Channels") ||
            !opened(MySqlExtrasView::openObjects(window, session), "Routines") ||
            !opened(MySqlExtrasView::openActivity(window, session), "Connections")) return false;
        // Time travel: MariaDB's fixture tables have history, and a tick on the line shows the table at that change.
        auto travel = MySqlExtrasView::openTimeTravel(window, session);
        bool travelled = readIn(travel);
        if (travelled && mariaDB) {
            const auto fact = [&](const char* name) {
                const auto found = std::ranges::find(travel->report.facts, name, &ServerFact::name);
                return found == travel->report.facts.end() ? std::string() : found->value;
            };
            // temporal_implicit sorts first; its one row was inserted, then updated.
            travelled = fact("Table") == "temporal_implicit" && travel->report.figure && fact("Rows then") == "1" &&
                travel->report.sections.front().table.rows.at(0).at(1) == "Current value";
            if (travelled) {
                travel->picked(travel, "change:0");
                travelled = readIn(travel) && fact("Rows then") == "1" && fact("As of") == fact("History from") &&
                    travel->report.sections.front().table.rows.at(0).at(1) == "Initial value";
            }
        } else if (travelled) travelled = !travel->report.figure && travel->report.caption.find("MariaDB") != std::string::npos;
        gtk_window_destroy(GTK_WINDOW(travel->window));
        if (!travelled) return false;
        return click(disconnect) && !session;
    }

    MySqlView(GtkWindow* window, GApplication* app, EngineConnectionLibrary* library = nullptr)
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
        identity = label("Disconnected");
        auto connection = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        address = gtk_password_entry_new();
        g_object_set(address, "placeholder-text", "mysql://user@localhost:3306/warehouse", nullptr);
        gtk_widget_set_hexpand(address, true);
        gtk_box_append(GTK_BOX(connection), address);
        connect = button(connection, "Connect", G_CALLBACK(+[](MySqlView* view) { view->open(); }));
        gtk_widget_add_css_class(connect, "suggested-action");
        disconnect = button(connection, "Disconnect", G_CALLBACK(+[](MySqlView* view) {
            view->session.reset();
            if (view->edits) view->edits->connectionChanged();
            gtk_editable_set_text(GTK_EDITABLE(view->address), "");
            gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view->editor)), "", 0);
            if (view->queries) view->queries->connect("");
            view->showSchema({});
            view->announceDisconnected();
            view->controls();
        }));
        cancel = button(connection, "Cancel", G_CALLBACK(+[](MySqlView* view) { g_cancellable_cancel(view->operation.get()); }));
        cancelButton = cancel;
        auto area = connectionArea(identity, connection);
        attachSavedConnections("mysql", {MySqlWorkspace::splitPassword, MySqlWorkspace::withPassword, MySqlWorkspace::signsIn},
            [this](const std::string& value) { connectAddress(value); },
            [this] { return std::string(text(address)); }, connection);
        notice = label("Enter a MySQL or MariaDB connection URI.");
        gtk_label_set_wrap(GTK_LABEL(notice), true);
        gtk_box_append(GTK_BOX(area), notice);
        adoptNotice(notice);

        // Sidebar: tables and views.
        auto explorer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_add_css_class(explorer, "sidebar-objects");
        gtk_box_append(GTK_BOX(explorer), capsLabel("Tables and views"));
        list = gtk_list_box_new();
        gtk_widget_add_css_class(list, "object-list");
        gtk_box_append(GTK_BOX(explorer), scroll(list, true));
        auto schemaTools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        gtk_widget_add_css_class(schemaTools, "sidebar-tools");
        refresh = button(schemaTools, "Refresh schema", G_CALLBACK(+[](MySqlView* view) {
            if (!view->session) return;
            auto result = std::make_shared<MySqlWorkspace::Overview>();
            view->work("Refreshing schema…", [result, session = view->session](GCancellable* cancel) {
                *result = session->discover(cancel);
            }, [view, result] { view->showSchema(std::move(*result)); });
        }));
        gtk_widget_add_css_class(refresh, "flat");
        auto serverButton = gtk_button_new_with_label("Server status");
        gtk_widget_add_css_class(serverButton, "flat");
        gtk_widget_set_tooltip_text(serverButton, "Version, uptime, connections and what is running on the server now");
        gtk_box_append(GTK_BOX(schemaTools), serverButton);
        g_signal_connect_swapped(serverButton, "clicked", G_CALLBACK(+[](MySqlView* view) {
            if (!view->session) return;
            ServerWindow::open(GTK_WINDOW(view->window), "MySQL and MariaDB", [current = view->session](GCancellable* cancel) { return current->serverStatus(cancel); });
        }), this);
        // Plugins: the MySQL and MariaDB equivalent of extensions (README, MySQL plugins).
        auto pluginsButton = gtk_button_new_with_label("Plugins");
        gtk_widget_add_css_class(pluginsButton, "flat");
        gtk_widget_set_tooltip_text(pluginsButton, "Every plugin with its type and status; on MariaDB also the plugins available to install");
        gtk_box_append(GTK_BOX(schemaTools), pluginsButton);
        g_signal_connect_swapped(pluginsButton, "clicked", G_CALLBACK(+[](MySqlView* view) {
            if (!view->session) return;
            InsightWindow::open(GTK_WINDOW(view->window), "MySQL and MariaDB plugins", "Plugins, storage engines and components",
                [current = view->session](GCancellable* cancel) { return MySqlPlugins::report(current->plugins(cancel)); });
        }), this);
        // Search: FULLTEXT indexes with MATCH … AGAINST, and vector columns with VEC_DISTANCE on MariaDB (README, MySQL search).
        auto searchButton = gtk_button_new_with_label("Search");
        gtk_widget_add_css_class(searchButton, "flat");
        gtk_widget_set_tooltip_text(searchButton, "FULLTEXT indexes searched with MATCH … AGAINST, and VECTOR columns with their nearest rows on MariaDB");
        gtk_box_append(GTK_BOX(schemaTools), searchButton);
        g_signal_connect_swapped(searchButton, "clicked", G_CALLBACK(+[](MySqlView* view) {
            if (!view->session) return;
            SearchWindow::open(GTK_WINDOW(view->window), "MySQL and MariaDB search", "FULLTEXT indexes and vector columns", "Full-text index or vector column",
                "parcel shipment   or   [0.1, 0.2, 0.3]",
                [current = view->session](GCancellable* cancel, const std::string& target, const std::string& text, bool run, std::vector<std::string>& targets) {
                    const auto reading = current->searchTargets(cancel);
                    for (const auto& f : reading.fullTexts) targets.push_back(MySqlSearch::targetName(f));
                    for (const auto& v : reading.vectors) targets.push_back(MySqlSearch::targetName(v));
                    const auto chosen = std::ranges::find(targets, target) != targets.end() ? target : targets.empty() ? "" : targets.front();
                    if (run && !chosen.empty()) {
                        for (const auto& f : reading.fullTexts)
                            if (MySqlSearch::targetName(f) == chosen) {
                                const auto found = current->searchFullText(f, reading.keys.contains(f.table) ? reading.keys.at(f.table) : std::vector<std::string>{},
                                    text, SearchHits::defaultLimit, cancel);
                                return MySqlSearch::report(reading, &found, "");
                            }
                        for (const auto& v : reading.vectors)
                            if (MySqlSearch::targetName(v) == chosen) {
                                const auto found = current->searchVector(reading, v, text, SearchHits::defaultLimit, cancel);
                                return MySqlSearch::report(reading, &found, "");
                            }
                    }
                    return MySqlSearch::report(reading, nullptr, "");
                });
        }), this);
        // Health: statement digests, full scans, unused and redundant indexes, table I/O, lock waits and the latest
        // deadlock, from the server's own instrumentation (README, MySQL and MariaDB health).
        auto healthButton = gtk_button_new_with_label("Health");
        gtk_widget_add_css_class(healthButton, "flat");
        gtk_widget_set_tooltip_text(healthButton, "The slowest statements, full scans, unused and redundant indexes, lock waits and the latest deadlock");
        gtk_box_append(GTK_BOX(schemaTools), healthButton);
        g_signal_connect_swapped(healthButton, "clicked", G_CALLBACK(+[](MySqlView* view) {
            if (!view->session) return;
            auto reading = std::make_shared<MySqlHealth::Reading>();
            InsightWindow::open(GTK_WINDOW(view->window), "MySQL and MariaDB health", "Health of this database",
                [current = view->session, reading](GCancellable* cancel) {
                    auto read = current->health(cancel);
                    auto report = MySqlHealth::report(read);
                    *reading = std::move(read);
                    return report;
                },
                [view, reading](const std::shared_ptr<InsightWindow::State>& state, const std::string& key) {
                    // A statement's bar copies its digest into the editor, with ? where its values were.
                    const auto index = static_cast<size_t>(std::atoi(key.c_str()));
                    if (!reading->digests || index >= reading->digests->size()) return;
                    gtk_window_destroy(GTK_WINDOW(state->window));
                    const auto& text = reading->digests->at(index).text;
                    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view->editor)), text.c_str(), -1);
                    set(view->notice, "Statement copied into the editor. Replace each ? with a value before running or explaining it.");
                });
        }), this);
        // Histograms, time travel, replication, schema objects and activity (README, MySQL and MariaDB extras).
        gtk_box_append(GTK_BOX(schemaTools), MySqlExtrasView::menu(GTK_WINDOW(window), [this] { return session; }));
        gtk_box_append(GTK_BOX(explorer), schemaTools);
        sidebarRoot = explorer;

        // Content: Rows / Columns / Indexes / Foreign keys / Version history, the SQL editor, then results.
        auto desk = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        gtk_widget_add_css_class(desk, "engine-content");
        auto tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
        rows = button(tools, "Rows", G_CALLBACK(+[](MySqlView* view) { view->browse(0, false); }));
        columns = button(tools, "Columns", G_CALLBACK(+[](MySqlView* view) { view->browse(0, true); }));
        indexes = button(tools, "Indexes", G_CALLBACK(+[](MySqlView* view) { view->metadata(true); }));
        foreignKeys = button(tools, "Foreign keys", G_CALLBACK(+[](MySqlView* view) { view->metadata(false); }));
        history = button(tools, "Version history", G_CALLBACK(+[](MySqlView* view) { view->versionHistory(); }));
        gtk_box_append(GTK_BOX(desk), toolbarRow(segmented(tools), {}));
        auto queryCaption = label("SQL query");
        gtk_widget_add_css_class(queryCaption, "fact-caption");
        gtk_box_append(GTK_BOX(desk), queryCaption);
        editor = gtk_text_view_new();
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(editor), true);
        gtk_widget_add_css_class(editor, "sql-editor");
        auto editorScroll = scroll(editor, false, 74);
        gtk_widget_add_css_class(editorScroll, "editor-frame");
        gtk_box_append(GTK_BOX(desk), editorScroll);
        auto execution = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        run = button(execution, "Run", G_CALLBACK(+[](MySqlView* view) { view->query(false); }));
        gtk_widget_add_css_class(run, "suggested-action");
        plan = button(execution, "Explain plan", G_CALLBACK(+[](MySqlView* view) { view->query(true); }));
        digests = button(execution, "Statement digests", G_CALLBACK(+[](MySqlView* view) { view->statementDigests(); }));
        for (auto tool : {plan, digests}) gtk_widget_add_css_class(tool, "tool");
        queries = std::make_unique<EngineQueryLibrary>(connectionLibrary(), "mysql", editor, QueryLanguage::mysql,
            [this] { if (gtk_widget_is_sensitive(run)) query(false); });
        queries->report = [this](const std::string& message) { set(notice, message); };
        auto spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_set_hexpand(spacer, true);
        gtk_box_append(GTK_BOX(execution), spacer);
        gtk_box_append(GTK_BOX(execution), queries->widget());
        gtk_box_append(GTK_BOX(desk), execution);
        auto paging = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        heading = label("Results");
        gtk_widget_add_css_class(heading, "fact-caption");
        gtk_widget_set_hexpand(heading, true);
        gtk_box_append(GTK_BOX(paging), heading);
        previous = button(paging, "Previous page", G_CALLBACK(+[](MySqlView* view) { view->browse(view->page - 1, false); }));
        next = button(paging, "Next page", G_CALLBACK(+[](MySqlView* view) { view->browse(view->page + 1, false); }));
        copy = button(paging, "Copy CSV", G_CALLBACK(+[](MySqlView* view) {
            gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(view->window)), view->gridOptions.projected(view->result).csv().c_str());
            set(view->notice, "Results copied as CSV.");
        }));
        exportCsv = button(paging, "Export CSV", G_CALLBACK(+[](MySqlView* view) { view->exportResults(false); }));
        exportJson = button(paging, "Export JSON", G_CALLBACK(+[](MySqlView* view) { view->exportResults(true); }));
        chart = button(paging, "Chart", G_CALLBACK(+[](MySqlView* view) {
            ResultChart::open(GTK_WINDOW(view->window), view->gridOptions.projected(view->result));
        }));
        gtk_widget_set_tooltip_text(chart, "Chart the rows on this page: bar, line, area, scatter, donut or a single number");
        gtk_widget_add_css_class(chart, "tool");
        for (auto tool : {previous, next, copy, exportCsv, exportJson}) gtk_widget_add_css_class(tool, "tool");
        gtk_box_append(GTK_BOX(desk), paging);
        StagedRowEdits::Host editHost;
        editHost.window = window;
        editHost.work = [this](const char* caption, std::function<void(GCancellable*)> background, std::function<void()> done) {
            work(caption, std::move(background), std::move(done));
        };
        editHost.idle = [this] { return !operation && session != nullptr; };
        editHost.say = [this](const std::string& message) { set(notice, message); };
        editHost.engine = [this] { return editEngine(); };
        editHost.connection = [this] { return session ? engineName + " · " + session->identity() : std::string(); };
        editHost.production = [this] { return productionConnection(); };
        editHost.showingRows = [this] { return this->paging && selection() >= 0; };
        editHost.rows = [this]() -> const Result& { return result; };
        editHost.grid = [this] { return gtk_widget_get_first_child(table); };
        editHost.reload = [this](const std::string& message) {
            // After the apply's operation has finished: read the page again, then say what was committed.
            struct Reload { MySqlView* view; std::string message; };
            g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, +[](gpointer data) -> gboolean {
                auto reload = static_cast<Reload*>(data);
                if (reload->view->operation) return G_SOURCE_CONTINUE;
                if (reload->view->paging) reload->view->browse(reload->view->page, false, reload->message);
                return G_SOURCE_REMOVE;
            }, new Reload{this, message}, +[](gpointer data) { delete static_cast<Reload*>(data); });
        };
        edits = std::make_unique<StagedRowEdits>(std::move(editHost));
        gtk_box_append(GTK_BOX(desk), edits->widget());
        table = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_widget_set_vexpand(table, true);
        gtk_box_append(GTK_BOX(table), relationalGrid(result, &gridOptions));
        gtk_box_append(GTK_BOX(desk), table);
        comparisonPanel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_box_append(GTK_BOX(comparisonPanel), capsLabel("Row comparison"));
        pairPicker = gtk_drop_down_new(nullptr, nullptr);
        gtk_accessible_update_property(GTK_ACCESSIBLE(pairPicker), GTK_ACCESSIBLE_PROPERTY_LABEL, "Row versions to compare", -1);
        gtk_box_append(GTK_BOX(comparisonPanel), pairPicker);
        comparisonNote = label("");
        gtk_box_append(GTK_BOX(comparisonPanel), comparisonNote);
        comparisonTable = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_widget_set_size_request(comparisonTable, -1, 190);
        gtk_box_append(GTK_BOX(comparisonPanel), comparisonTable);
        gtk_widget_set_visible(comparisonPanel, false);
        gtk_box_append(GTK_BOX(desk), comparisonPanel);
        g_signal_connect(pairPicker, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto view = static_cast<MySqlView*>(data);
            if (view->pageRoot && gtk_widget_get_realized(view->pageRoot)) view->showDifference();
        }), this);
        auto root = desk;
        g_signal_connect_swapped(address, "changed", G_CALLBACK(+[](MySqlView* view) { view->controls(); }), this);
        g_signal_connect_swapped(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)), "changed",
            G_CALLBACK(+[](MySqlView* view) { view->controls(); }), this);
        g_signal_connect(list, "row-selected", G_CALLBACK(+[](GtkListBox* list, GtkListBoxRow* item, gpointer data) {
            auto view = static_cast<MySqlView*>(data);
            if (view->updating || view->operation || !view->pageRoot || !gtk_widget_get_realized(view->pageRoot) ||
                gtk_widget_get_root(GTK_WIDGET(list)) != GTK_ROOT(view->window)) return;
            view->paging = false;
            view->showResult({}, "Results");
            const auto index = item ? gtk_list_box_row_get_index(item) : -1;
            view->edits->tableOpened(index >= 0 && static_cast<size_t>(index) < view->relations.size() ?
                std::optional(view->relations[index].name) : std::nullopt);
            view->controls();
            if (item) view->browse(0, false);
        }), this);
        pageRoot = root;
        bindWorkspaceShortcuts(root, run, cancel);
        controls();
    }
};
