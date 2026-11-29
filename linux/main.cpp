#include "database.hpp"
#include "cell_json_preview.hpp"
#include "workspace_store.hpp"
#include "result_chart.hpp"
#include "result_grid.hpp"
#include "relational_grid.hpp"
#include "postgres_plan.hpp"
#include "command_palette.hpp"
#include "connection_library.hpp"
#include "connection_editor.hpp"
#include "sql_language.hpp"
#include "sql_highlighter.hpp"
#include "profile_passwords.hpp"
#include "mongo_view.hpp"
#include "redis_view.hpp"
#include "sqlite_view.hpp"
#include "mysql_view.hpp"
#include "arango_view.hpp"
#include "cql_view.hpp"
#include "extension_guide.hpp"
#include "rowdy_art.hpp"

#include <gtk/gtk.h>
#include <adwaita.h>

#include <functional>
#include <future>
#include <filesystem>
#include <iostream>
#include <limits>
#include <map>
#include <numeric>
#include <ranges>
#include <set>
#include <thread>
#include <array>

namespace {
constexpr std::array relationTitles{"Rows", "Columns", "Indexes", "Foreign keys", "Relationships", "Overview"};
constexpr int resultGridFirstDataColumn = 2;

const char* vectorGroupColor(bool present, size_t index) {
    constexpr std::array palette{
        "#4285d4", "#bc5033", "#399453", "#9663c7", "#ba8118", "#218994", "#bb4477", "#527d30", "#a96339", "#5163b3",
        "#2a9dcc", "#d15427", "#718c27", "#ad559e", "#2d7b61", "#9d653d", "#7664d0", "#c64f51", "#2b9c8a", "#8e812a"
    };
    return present ? palette.at(index) : "#7e7e84";
}

std::string decodeSQLFile(std::string_view bytes) {
    const std::pair<std::string_view, const char*> encodings[] = {
        {std::string_view("\xFF\xFE\x00\x00", 4), "UTF-32LE"}, {std::string_view("\x00\x00\xFE\xFF", 4), "UTF-32BE"},
        {"\xFF\xFE", "UTF-16LE"}, {"\xFE\xFF", "UTF-16BE"}, {"\xEF\xBB\xBF", "UTF-8"}
    };
    std::unique_ptr<char, decltype(&g_free)> converted(nullptr, g_free);
    for (const auto& [signature, encoding] : encodings) {
        if (!bytes.starts_with(signature)) continue;
        bytes.remove_prefix(signature.size());
        gsize written{};
        if (std::string_view(encoding) != "UTF-8" && !bytes.empty()) {
            gsize read{};
            converted.reset(g_convert(bytes.data(), bytes.size(), "UTF-8", encoding, &read, &written, nullptr));
            if (!converted || read != bytes.size())
                throw std::runtime_error("This file does not contain valid SQL text. Use UTF-8 or a Unicode file with a byte-order mark.");
            bytes = {converted.get(), written};
        }
        break;
    }
    if (!bytes.empty() && !g_utf8_validate(bytes.data(), bytes.size(), nullptr))
        throw std::runtime_error("This file does not contain valid SQL text. Use UTF-8 or a Unicode file with a byte-order mark.");
    return std::string(bytes);
}

void limitSQLFileDialog(GtkFileDialog* dialog) {
    auto filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
    auto filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "SQL files");
    gtk_file_filter_add_suffix(filter, "sql");
    g_list_store_append(filters, filter);
    gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
    gtk_file_dialog_set_default_filter(dialog, filter);
    g_object_unref(filter);
    g_object_unref(filters);
}

GtkWidget* label(const std::string& text) {
    auto widget = gtk_label_new(text.c_str());
    gtk_label_set_xalign(GTK_LABEL(widget), 0);
    return widget;
}

GtkWidget* scroller(GtkWidget* child) {
    auto scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), child);
    gtk_widget_set_vexpand(scroll, true);
    return scroll;
}

void pad(GtkWidget* widget, int amount) {
    gtk_widget_set_margin_start(widget, amount);
    gtk_widget_set_margin_end(widget, amount);
    gtk_widget_set_margin_top(widget, amount);
    gtk_widget_set_margin_bottom(widget, amount);
}

struct RelationshipDiagram {
    static constexpr double pitchX = 252, pitchY = 104, cardWidth = 172;
    struct Edge { size_t source, target; };
    std::vector<Relation> tables;
    std::vector<Edge> edges;
    std::vector<GtkWidget*> cards;
    GtkWidget *canvas{}, *fixed{}, *scale{};
    double zoom = 1;

    size_t addTable(const Relation& table) {
        auto match = std::find_if(tables.begin(), tables.end(), [&](const Relation& item) {
            return item.schema == table.schema && item.name == table.name;
        });
        if (match != tables.end()) return match - tables.begin();
        tables.push_back(table);
        return tables.size() - 1;
    }

    void resize(double scale) {
        zoom = scale;
        auto width = static_cast<int>(zoom * pitchX * std::min<size_t>(3, tables.size()));
        auto height = static_cast<int>(zoom * pitchY * ((tables.size() + 2) / 3));
        gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(canvas), width);
        gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(canvas), height);
        for (size_t i = 0; i < cards.size(); ++i) {
            gtk_widget_set_size_request(cards[i], zoom * cardWidth, zoom * 52);
            gtk_fixed_move(GTK_FIXED(fixed), cards[i], zoom * (x(i) - cardWidth / 2), zoom * (y(i) - 26));
        }
        gtk_widget_queue_draw(canvas);
    }

    static double x(size_t index) { return pitchX * (index % 3 + 0.5); }
    static double y(size_t index) { return pitchY * (index / 3 + 0.5); }

    void draw(GtkWidget* widget, cairo_t* cr) const {
        GdkRGBA color;
        gtk_widget_get_color(widget, &color);
        cairo_set_source_rgba(cr, color.red, color.green, color.blue, 0.72);
        cairo_scale(cr, zoom, zoom);
        cairo_set_line_width(cr, 1.5);
        for (const auto& edge : edges) {
            const auto fromX = x(edge.source), toX = x(edge.target);
            if (y(edge.source) == y(edge.target) && std::abs(fromX - toX) > pitchX) {
                const auto top = y(edge.target) - 26;
                cairo_move_to(cr, fromX, top);
                cairo_line_to(cr, fromX, top - 15);
                cairo_line_to(cr, toX, top - 15);
                cairo_line_to(cr, toX, top);
                cairo_move_to(cr, toX - 4, top - 7);
                cairo_line_to(cr, toX, top);
                cairo_line_to(cr, toX + 4, top - 7);
                continue;
            }
            const auto startX = fromX + (fromX > toX ? -1 : 1) * cardWidth / 2;
            const auto endX = toX + (fromX < toX ? -1 : 1) * cardWidth / 2;
            const auto startY = y(edge.source) - (edge.source == edge.target ? 11 : 0);
            const auto endY = y(edge.target) + (edge.source == edge.target ? 11 : 0);
            const auto controlX = fromX == toX ? startX + 29 : (startX + endX) / 2;
            const auto headX = endX + (controlX < endX ? -7 : 7);
            cairo_move_to(cr, startX, startY);
            cairo_curve_to(cr, controlX, startY, controlX, endY, endX, endY);
            cairo_move_to(cr, headX, endY - 4);
            cairo_line_to(cr, endX, endY);
            cairo_line_to(cr, headX, endY + 4);
        }
        cairo_stroke(cr);
    }
};

struct Workspace {
    static constexpr WindowPlacement startupPlacement{1200, 740, false};
    struct SurveyPalette {
        const char *paper, *ink, *header, *heading, *line, *field, *accent, *accentText;
        bool dark;
    };
    static constexpr std::array surveyPalettes{
        SurveyPalette{"#faf9f3", "#183b31", "#073e32", "#e2ebdf", "#ced9cf", "#fffdf7", "#c83515", "#ffffff", false},
        SurveyPalette{"#eaf3fc", "#102a4b", "#092a52", "#d6e7fa", "#aec7e3", "#f4f9ff", "#0747c5", "#ffffff", false},
        SurveyPalette{"#fcefe8", "#361c30", "#421936", "#f4dbd6", "#cfadae", "#fff7f2", "#a63817", "#ffffff", false},
        SurveyPalette{"#102521", "#e8f0e9", "#0a322a", "#25483d", "#365b4d", "#0b211d", "#f0ad49", "#102521", true},
        SurveyPalette{"#121e32", "#eff4ff", "#0a1428", "#253654", "#405577", "#0e192d", "#9aafff", "#0a1428", true},
    };
    static_assert(surveyPalettes.size() + 1 == appearanceKeys.size());
    std::unique_ptr<GtkCssProvider, decltype(&g_object_unref)> appearanceCSS{nullptr, g_object_unref};
    WorkspaceAppearance appearance = WorkspaceAppearance::system;
    GtkApplication* app;
    GtkWidget *notebook{}, *explain{}, *exportButton{}, *extensions{}, *activity{}, *vectors{}, *historyButton{};
    GtkWidget *largestTablesButton{}, *idleIndexesButton{};
    GtkWidget *window{}, *entry{}, *connect{}, *objects{}, *title{}, *status{}, *output{}, *run{};
    GtkWidget *mongoWindow{}, *redisWindow{}, *sqliteWindow{}, *mySqlWindow{}, *cqlWindow{}, *arangoWindow{};
    GtkWidget *inspector{}, *removeTab{}, *endpoint{}, *disconnectButton{};
    GtkWidget* cellMenu{};
    GtkWidget *passwordEntry{}, *profilePicker{}, *profileSave{}, *profileName{};
    GtkWidget *profileProduction{}, *profilePasswordPolicy{}, *profileNotice{}, *productionBadge{};
    GtkWidget *profileEditor{}, *profileRemove{};
    GtkWidget* sshButton{};
    bool activeProduction = false;
    GtkWidget *writeToggle{}, *writeLabel{}, *stageInsert{}, *stageUpdate{}, *stageDelete{}, *reviewButton{};
    GtkWidget *stagedChangesBar{}, *stagedChangesLabel{}, *discardChangesButton{};
    GtkWidget* chartButton{};
    GtkWidget* relationshipButton{};
    GtkWidget *objectExplorer{}, *explorerToggle{};
    GtkWidget* explorerSearch{};
    GtkWidget* refreshSchemaButton{};
    GtkWidget* refreshTableButton{};
    GtkWidget* commandsButton{};
    GtkWidget* appearancePicker{};
    GtkWidget *previousPage{}, *nextPage{}, *pageSummary{};
    GtkWidget *resultTools{}, *gridSearch{}, *gridSummary{}, *resetGridButton{}, *copyGridSelection{};
    GtkWidget *rowPreview{}, *planHost{}, *closePlan{};
    GtkWidget *formatButton{}, *completionButton{};
    GtkWidget *runAll{}, *resultPicker{}, *queryCaret{};
    GtkWidget* readOnlySQL{};
    GtkWidget *reopenButton{}, *queryTools{};
    GtkWidget* copyQueryRow{};
    GtkWidget* savedChartsButton{};
    GtkWidget *moveTabLeft{}, *moveTabRight{};
    GtkWidget* cancelSQLButton{};
    GtkWidget* connectionLibraryButton{};
    GtkWidget *mainPages{}, *homePage{}, *homeToggle{}, *homeIdentity{}, *homeFactsLabel{}, *homeRoutes{};
    GtkWidget *findObjectArt{}, *offlineArt{};
    GtkWidget *homeInsights{}, *homeRefresh{};
    GtkWidget *homeTables{}, *homeConnections{}, *homeNew{};
    GtkWidget *homeExtensionMenu{}, *explorerExtensionMenu{};
    std::vector<ExtensionInsight::Destination> installedDestinations;
    GtkWidget *homeRecentConnections{}, *homeRecentQueries{};
    std::vector<std::pair<std::string, std::string>> homeConnectionItems;
    std::vector<std::string> homeQueryItems;
    std::uint64_t homeRequest = 0;
    std::optional<std::uint64_t> homeFactsGeneration;
    bool syncingProfileNames = false;
    GtkWidget* displayedQueryEditor{};
    bool updatingResults = false;
    std::array<GtkWidget*, relationTitles.size()> relationTabs{};
    struct QueryTab {
        GtkWidget* editor;
        std::string title;
        Result result;
        std::string heading = "Query results";
        std::vector<Result> batch;
        size_t selectedResult = 0;
        bool favorite = false;
        std::vector<ResultChart::Definition> charts;
        std::vector<std::shared_ptr<const PostgresPlan>> plans;
        std::optional<size_t> selectedPlan;
    };
    std::vector<QueryTab> queryTabs;
    unsigned nextTab = 1;
    Result displayed;
    ResultGridOptions gridOptions;
    std::map<size_t, int> resultColumnWidths;
    std::vector<size_t> visibleResultRows;
    std::optional<Relation> resultRelation, inspectedRelation;
    std::optional<RelationBookmark> lastRelation;
    WorkspaceOutput lastOutput = WorkspaceOutput::query;
    bool restoringRelationSelection = false;
    size_t tablePage = 0;
    static constexpr size_t noRow = std::numeric_limits<size_t>::max();
    size_t selectedRow = noRow;
    std::set<size_t> checkedRows;
    std::vector<RowChange> pending;
    std::string uri;
    std::string sourceUri;
    std::optional<SshSettings> configuredSsh, connectedSsh;
    std::optional<SavedConnection> activeProfileSettings;
    std::string enteredSshSecret, sessionSshSecret;
    std::shared_ptr<SshTunnel> tunnel;
    std::string password, activeProfile;
    WorkspaceStore store;
    std::vector<SavedConnection> profiles;
    SessionProfilePasswords sessionProfilePasswords;
    std::map<std::string, std::string> connectionFailures;
    std::set<std::string> retryPassword;
    bool profileStoreReady = false;
    bool workspaceWritable = true;
    bool restoring = false;
    guint pendingSave = 0;
    std::vector<SQLHistoryEntry> history;
    QueryLibrary library;
    bool libraryWritable = true;
    std::vector<Relation> relations;
    int selection = -1;
    bool busy = false;
    std::shared_ptr<SQLCancellation> sqlCancellation;
    bool cancellingSQL = false;
    bool closing = false;
    bool startupCheck = false;
    bool startupPassed = false;
    struct SessionEvent { std::string time, timestamp, message; };
    std::vector<SessionEvent> sessionEvents;
    GtkWidget *sessionLogPopover{}, *sessionLogSearch{}, *sessionLogList{}, *sessionLogEmpty{};
    GtkWidget* elapsedOperation{};
    gint64 operationStarted{};
    guint operationClock{};

    using Completion = std::function<void(Result)>;
    using SQLDiagnostic = std::function<void(const PostgresStatementError&)>;
    using ConnectionDiagnostic = std::function<void(const std::optional<ConnectionProbeFailure>&)>;
    struct Request {
        Workspace* workspace;
        Completion complete;
        Result result;
        std::string error;
        SQLDiagnostic diagnose;
        std::optional<PostgresStatementError> statementError;
        ConnectionDiagnostic reportConnectionFailure;
        std::optional<ConnectionProbeFailure> connectionFailure;
    };

    explicit Workspace(GtkApplication* application) : app(application) {}
    ~Workspace() { if (operationClock) g_source_remove(operationClock); }

    void showOperationTime(bool running) {
        const auto seconds = (g_get_monotonic_time() - operationStarted) / G_TIME_SPAN_SECOND;
        const std::unique_ptr<char, decltype(&g_free)> display(g_strdup_printf("%s · %02" G_GINT64_FORMAT ":%02" G_GINT64_FORMAT,
            running ? "Running" : "Last operation", seconds / 60, seconds % 60), g_free);
        gtk_label_set_text(GTK_LABEL(elapsedOperation), display.get());
    }

    void recordSessionEvent() {
        const auto message = gtk_label_get_text(GTK_LABEL(status));
        if (std::ranges::all_of(std::string_view(message), [](char character) { return g_ascii_isspace(character); })) return;
        const auto length = std::min<glong>(1200, g_utf8_strlen(message, -1));
        const std::unique_ptr<char, decltype(&g_free)> entry(g_utf8_substring(message, 0, length), g_free);
        if (!sessionEvents.empty() && sessionEvents.back().message == entry.get()) return;
        const std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> now(g_date_time_new_now_local(), g_date_time_unref);
        const std::unique_ptr<char, decltype(&g_free)> time(g_date_time_format(now.get(), "%X"), g_free);
        const std::unique_ptr<char, decltype(&g_free)> timestamp(g_date_time_format(now.get(), "%c"), g_free);
        sessionEvents.push_back({time.get(), timestamp.get(), entry.get()});
        if (sessionEvents.size() > 200) sessionEvents.erase(sessionEvents.begin());
        if (gtk_widget_get_visible(sessionLogPopover)) renderSessionLog();
    }

    void renderSessionLog() {
        const auto list = GTK_LIST_BOX(sessionLogList);
        gtk_list_box_remove_all(list);
        std::unique_ptr<char, decltype(&g_free)> search(g_strdup(gtk_editable_get_text(GTK_EDITABLE(sessionLogSearch))), g_free);
        const std::unique_ptr<char, decltype(&g_free)> filter(g_utf8_casefold(g_strstrip(search.get()), -1), g_free);
        for (const auto& event : sessionEvents | std::views::reverse) {
            if (*filter) {
                const std::unique_ptr<char, decltype(&g_free)> folded(g_utf8_casefold(event.message.c_str(), -1), g_free);
                if (!g_strstr_len(folded.get(), -1, filter.get())) continue;
            }
            auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
            pad(row, 6);
            auto time = label(event.time.c_str());
            gtk_widget_add_css_class(time, "dim-label");
            gtk_widget_set_valign(time, GTK_ALIGN_START);
            gtk_box_append(GTK_BOX(row), time);
            auto message = label(event.message.c_str());
            gtk_widget_set_hexpand(message, true);
            gtk_label_set_wrap(GTK_LABEL(message), true);
            gtk_label_set_wrap_mode(GTK_LABEL(message), PANGO_WRAP_WORD_CHAR);
            gtk_label_set_selectable(GTK_LABEL(message), true);
            gtk_box_append(GTK_BOX(row), message);
            auto copy = gtk_button_new_with_label("Copy");
            gtk_widget_set_valign(copy, GTK_ALIGN_START);
            gtk_widget_set_tooltip_text(copy, "Copy log entry");
            g_object_set_data_full(G_OBJECT(copy), "session-entry", g_strdup((event.timestamp + "  " + event.message).c_str()), g_free);
            g_signal_connect(copy, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer) {
                const auto entry = static_cast<const char*>(g_object_get_data(G_OBJECT(button), "session-entry"));
                gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(button)), entry);
            }), nullptr);
            gtk_box_append(GTK_BOX(row), copy);
            gtk_list_box_append(list, row);
        }
        const bool empty = !gtk_widget_get_first_child(sessionLogList);
        gtk_label_set_text(GTK_LABEL(sessionLogEmpty), sessionEvents.empty() ? "No messages in this session yet." : "No messages match this search.");
        gtk_widget_set_visible(sessionLogEmpty, empty);
    }

    GtkWidget* buildSessionLog() {
        sessionLogPopover = gtk_popover_new();
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(body, 10);
        gtk_widget_set_size_request(body, 550, 290);
        auto description = label("Workspace messages from this run are kept in memory.");
        gtk_widget_add_css_class(description, "dim-label");
        gtk_box_append(GTK_BOX(body), description);
        sessionLogSearch = gtk_search_entry_new();
        g_object_set(sessionLogSearch, "placeholder-text", "Search the session log", nullptr);
        gtk_accessible_update_property(GTK_ACCESSIBLE(sessionLogSearch), GTK_ACCESSIBLE_PROPERTY_LABEL, "Search the session log", -1);
        gtk_box_append(GTK_BOX(body), sessionLogSearch);
        sessionLogEmpty = label("No messages in this session yet.");
        gtk_box_append(GTK_BOX(body), sessionLogEmpty);
        sessionLogList = gtk_list_box_new();
        gtk_list_box_set_selection_mode(GTK_LIST_BOX(sessionLogList), GTK_SELECTION_NONE);
        auto scroll = gtk_scrolled_window_new();
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), sessionLogList);
        gtk_widget_set_vexpand(scroll, true);
        gtk_box_append(GTK_BOX(body), scroll);
        gtk_popover_set_child(GTK_POPOVER(sessionLogPopover), body);
        g_signal_connect_swapped(sessionLogPopover, "show", G_CALLBACK(+[](Workspace* self) { self->renderSessionLog(); }), this);
        g_signal_connect_swapped(sessionLogSearch, "search-changed", G_CALLBACK(+[](Workspace* self) { self->renderSessionLog(); }), this);
        auto toggle = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(toggle), "Session log");
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(toggle), sessionLogPopover);
        gtk_widget_set_valign(toggle, GTK_ALIGN_CENTER);
        return toggle;
    }

    void refreshPalette(AdwStyleManager* styles) const {
        std::string css = R"css(
            .workspace-title { font-size: 25px; font-weight: 700; }
            .column-heading { font-weight: 700; }
            .result label { padding: 8px 12px; }
            .survey-brand { font-size: 18px; font-weight: 700; }
            .survey-search { min-height: 30px; padding: 0 12px; border-radius: 5px; font-size: 13px; font-weight: 400; }
            .survey-search-keys { font-size: 11px; opacity: 0.75; }
        )css";
        if (!adw_style_manager_get_high_contrast(styles)) {
            const auto palette = appearance == WorkspaceAppearance::system
                ? (adw_style_manager_get_dark(styles) ? WorkspaceAppearance::pineNight : WorkspaceAppearance::surveyPaper)
                : appearance;
            const auto& colors = surveyPalettes.at(static_cast<size_t>(palette) - 1);
            const std::pair<const char*, const char*> tokens[] = {
                {"survey_paper", colors.paper}, {"survey_ink", colors.ink}, {"survey_header", colors.header},
                {"survey_heading", colors.heading}, {"survey_line", colors.line},
                {"window_bg_color", "@survey_paper"}, {"window_fg_color", "@survey_ink"},
                {"view_bg_color", colors.field}, {"view_fg_color", "@survey_ink"},
                {"card_bg_color", colors.field}, {"card_fg_color", "@survey_ink"},
                {"accent_bg_color", colors.accent}, {"accent_fg_color", colors.accentText}, {"accent_color", "@accent_bg_color"},
            };
            for (const auto& [name, color] : tokens)
                css += std::string("@define-color ") + name + " " + color + ";\n";
            css += R"css(
                .survey { background: @survey_paper; color: @survey_ink; }
                .survey-header { background: @survey_header; color: white; }
                .survey-header .survey-search { background: #e9efe4; color: #264b40; }
                .survey-header .survey-search:hover { background: #f4f7f0; }
                .survey-header .survey-action,
                .survey-header dropdown > button { background: transparent; color: white; }
                .survey-header .survey-action:hover,
                .survey-header dropdown > button:hover { background: rgba(255,255,255,0.14); }
                .column-heading { background: @survey_heading; }
                .result label { border-bottom: 1px solid @survey_line; }
            )css";
        }
        gtk_css_provider_load_from_string(appearanceCSS.get(), css.c_str());
        if (closing) return;
        const auto dark = adw_style_manager_get_dark(styles);
        const auto highContrast = adw_style_manager_get_high_contrast(styles);
        for (const auto& tab : queryTabs) {
            auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(tab.editor));
            if (auto highlighter = SQLHighlighter::forBuffer(buffer)) highlighter->setAppearance(dark, highContrast);
        }
    }

    void applyAppearance(WorkspaceAppearance choice) {
        appearance = choice;
        auto setting = ADW_COLOR_SCHEME_DEFAULT;
        if (choice != WorkspaceAppearance::system)
            setting = surveyPalettes.at(static_cast<size_t>(choice) - 1).dark
                ? ADW_COLOR_SCHEME_FORCE_DARK : ADW_COLOR_SCHEME_FORCE_LIGHT;
        auto styles = adw_style_manager_get_default();
        adw_style_manager_set_color_scheme(styles, setting);
        refreshPalette(styles);
    }

    void installAppearance() {
        if (appearanceCSS) return;
        appearanceCSS.reset(gtk_css_provider_new());
        gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(appearanceCSS.get()),
            GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
        auto styles = adw_style_manager_get_default();
        auto changed = +[](GObject* source, GParamSpec*, gpointer data) {
            static_cast<Workspace*>(data)->refreshPalette(ADW_STYLE_MANAGER(source));
        };
        g_signal_connect(styles, "notify::dark", G_CALLBACK(changed), this);
        g_signal_connect(styles, "notify::high-contrast", G_CALLBACK(changed), this);
        applyAppearance(WorkspaceAppearance::system);
    }

    const SavedConnection* selectedConnection() const {
        auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(profilePicker));
        return index > 0 && index <= profiles.size() ? &profiles[index - 1] : nullptr;
    }

    GtkStringList* profileNames() const {
        return GTK_STRING_LIST(gtk_drop_down_get_model(GTK_DROP_DOWN(profilePicker)));
    }

    void updateControls() {
        if (findObjectArt && offlineArt) {
            gtk_widget_set_visible(findObjectArt, !uri.empty());
            gtk_widget_set_visible(offlineArt, uri.empty());
        }
        if (busy && !operationStarted) {
            operationStarted = g_get_monotonic_time();
            showOperationTime(true);
            operationClock = g_timeout_add_seconds(1, +[](gpointer data) -> gboolean {
                auto self = static_cast<Workspace*>(data);
                if (self->closing) {
                    self->operationClock = 0;
                    return G_SOURCE_REMOVE;
                }
                self->showOperationTime(true);
                return G_SOURCE_CONTINUE;
            }, this);
        } else if (!busy && operationStarted) {
            showOperationTime(false);
            operationStarted = 0;
            if (operationClock) g_clear_handle_id(&operationClock, g_source_remove);
        }
        gtk_widget_set_visible(cancelSQLButton, sqlCancellation != nullptr);
        gtk_widget_set_sensitive(cancelSQLButton, !cancellingSQL);
        if (sqlCancellation) {
            const char* label = "Cancel SQL";
            switch (sqlCancellation->kind) {
                case SQLCancellation::Kind::read: label = "Cancel read"; break;
                case SQLCancellation::Kind::stagedChanges: label = "Cancel changes"; break;
                case SQLCancellation::Kind::extensionChange: label = "Cancel extension change"; break;
                case SQLCancellation::Kind::sql: break;
            }
            gtk_button_set_label(GTK_BUTTON(cancelSQLButton), label);
        }
        gtk_widget_set_sensitive(entry, !busy);
        gtk_widget_set_sensitive(passwordEntry, !busy);
        gtk_widget_set_sensitive(profilePicker, !busy);
        gtk_widget_set_sensitive(profileSave, !busy);
        gtk_widget_set_sensitive(connectionLibraryButton, !busy && profileStoreReady);
        gtk_widget_set_sensitive(sshButton, !busy);
        gtk_button_set_label(GTK_BUTTON(sshButton), configuredSsh ? "SSH on…" : "SSH…");
        gtk_widget_set_visible(productionBadge, activeProduction);
        gtk_widget_set_sensitive(connect, !busy && pending.empty());
        gtk_widget_set_sensitive(disconnectButton, !busy && pending.empty() && !uri.empty());
        gtk_widget_set_sensitive(objects, !busy);
        gtk_widget_set_sensitive(refreshSchemaButton, !busy && !uri.empty());
        gtk_widget_set_sensitive(refreshTableButton, canRefreshTableView());
        gtk_widget_set_sensitive(explorerExtensionMenu, !busy);
        gtk_widget_set_sensitive(run, !busy && !uri.empty());
        gtk_widget_set_sensitive(runAll, !busy && !uri.empty());
        gtk_widget_set_sensitive(readOnlySQL, !busy && !uri.empty());
        gtk_widget_set_sensitive(resultPicker, !busy);
        gtk_widget_set_sensitive(closePlan, !busy);
        gtk_widget_set_sensitive(explain, !busy && !uri.empty());
        gtk_widget_set_sensitive(exportButton, !busy && !displayed.columns.empty());
        gtk_widget_set_sensitive(chartButton, !busy && !visibleResultRows.empty());
        gtk_widget_set_visible(resultTools, !displayed.columns.empty());
        gtk_widget_set_sensitive(resultTools, !busy);
        gtk_widget_set_sensitive(resetGridButton, !gridOptions.search.empty() || !gridOptions.filters.empty() || gridOptions.sort.has_value());
        gtk_widget_set_sensitive(copyGridSelection, !checkedRows.empty() || selectedRow < displayed.rows.size());
        gtk_widget_set_sensitive(relationshipButton, !busy && selection >= 0 && !uri.empty());
        gtk_widget_set_sensitive(commandsButton, !busy);
        auto browsing = resultRelation && selection >= 0 && *resultRelation == relations.at(static_cast<size_t>(selection));
        gtk_widget_set_visible(previousPage, browsing);
        gtk_widget_set_visible(nextPage, browsing);
        gtk_widget_set_visible(pageSummary, browsing);
        gtk_widget_set_sensitive(previousPage, browsing && !busy && pending.empty() && tablePage > 0);
        gtk_widget_set_sensitive(nextPage, browsing && !busy && pending.empty() && displayed.truncated);
        gtk_widget_set_sensitive(formatButton, !busy && !queryTabs.empty());
        gtk_widget_set_sensitive(completionButton, !busy && !queryTabs.empty());
        gtk_widget_set_sensitive(extensions, !busy);
        gtk_widget_set_sensitive(activity, !busy);
        gtk_widget_set_sensitive(largestTablesButton, !busy && !uri.empty());
        gtk_widget_set_sensitive(idleIndexesButton, !busy && !uri.empty());
        gtk_widget_set_sensitive(vectors, !busy && !uri.empty());
        gtk_widget_set_sensitive(historyButton, !busy);
        gtk_widget_set_sensitive(notebook, !busy);
        gtk_widget_set_sensitive(removeTab, !busy && queryTabs.size() > 1);
        gtk_widget_set_sensitive(queryTools, !busy && !queryTabs.empty());
        gtk_widget_set_sensitive(copyQueryRow, !busy && selectedRow < displayed.rows.size());
        const auto query = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        gtk_widget_set_sensitive(savedChartsButton, !busy && query >= 0 &&
                                 static_cast<size_t>(query) < queryTabs.size() && !queryTabs[query].charts.empty());
        gtk_widget_set_sensitive(moveTabLeft, !busy && query > 0);
        gtk_widget_set_sensitive(moveTabRight, !busy && query >= 0 && static_cast<size_t>(query + 1) < queryTabs.size());
        gtk_widget_set_sensitive(reopenButton, !busy && !library.closed.empty());
        for (auto tab : relationTabs)
            gtk_widget_set_sensitive(tab, !busy && selection >= 0);
        gtk_widget_set_sensitive(writeToggle, !busy && !uri.empty());
        auto enabled = writeEnabled() && !busy && resultRelation && resultRelation->editable();
        gtk_widget_set_sensitive(stageInsert, enabled && changeGranted(ChangeKind::insert));
        auto keyed = enabled && resultRelation->keyed;
        const auto hasSnapshot = selectedRow < displayed.snapshots.size();
        gtk_widget_set_sensitive(stageUpdate, keyed && hasSnapshot && changeGranted(ChangeKind::update));
        gtk_widget_set_sensitive(stageDelete, keyed && changeGranted(ChangeKind::remove) && (hasSnapshot || !checkedRows.empty()));
        const auto deleteTitle = checkedRows.empty() ? std::string("Stage delete") :
            "Stage delete (" + std::to_string(checkedRows.size()) + ")";
        gtk_button_set_label(GTK_BUTTON(stageDelete), deleteTitle.c_str());
        gtk_widget_set_sensitive(reviewButton, !busy && !pending.empty());
        gtk_button_set_label(GTK_BUTTON(reviewButton), writeEnabled() && !stagedTargetUnavailable() ? "Review & apply" : "Review changes");
        gtk_widget_set_sensitive(discardChangesButton, !busy && !pending.empty());
        gtk_widget_set_visible(stagedChangesBar, !pending.empty() || resultRelation.has_value());
        auto note = pending.empty() && resultRelation ? (displayed.partialProjection ?
            "Showing columns readable by this role. Staging row changes requires table-wide SELECT." :
            resultRelation->rowEditNote(writeEnabled(), displayed.rowEditAccess)) : "";
        if (note.empty()) note = RowChange::batchSummary(pending);
        gtk_label_set_text(GTK_LABEL(stagedChangesLabel), note.c_str());
        std::string access;
        if (writeEnabled()) access = "Row edits enabled";
        if (!gtk_check_button_get_active(GTK_CHECK_BUTTON(readOnlySQL))) {
            if (!access.empty()) access += " · ";
            access += "SQL writes require review";
        }
        gtk_label_set_text(GTK_LABEL(writeLabel), access.empty() ? "Read-only" : access.c_str());
        updateHome();
    }

    void switchHome(bool show) {
        gtk_stack_set_visible_child_name(GTK_STACK(mainPages), show ? "home" : "workbench");
        gtk_button_set_label(GTK_BUTTON(homeToggle), show ? "Workbench" : "Home");
        if (show) updateHome();
    }

    void toggleObjectExplorer() {
        const bool show = !gtk_widget_get_visible(objectExplorer);
        gtk_widget_set_visible(objectExplorer, show);
        const auto description = show ? "Hide object explorer" : "Show object explorer";
        gtk_widget_set_tooltip_text(explorerToggle, description);
        gtk_accessible_update_property(GTK_ACCESSIBLE(explorerToggle), GTK_ACCESSIBLE_PROPERTY_LABEL, description, -1);
        if (show && !busy) gtk_widget_grab_focus(explorerSearch);
    }

    bool handleTableShortcut(guint key, GdkModifierType modifiers) {
        if (!(modifiers & GDK_ALT_MASK) || (modifiers & (GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_SUPER_MASK | GDK_META_MASK)) ||
            gtk_stack_get_visible_child(GTK_STACK(mainPages)) == homePage) return false;
        if (key == GDK_KEY_0) {
            toggleObjectExplorer();
            return true;
        }
        if (busy || uri.empty() || selection < 0 || key < GDK_KEY_1 ||
            key - GDK_KEY_1 >= relationTitles.size()) return false;
        const auto view = static_cast<RelationSection>(key - GDK_KEY_1);
        if (view == RelationSection::relationships) openRelationships();
        else inspect(view);
        return true;
    }

    GtkWidget* actionButton(GtkWidget* group, const std::string& title, std::function<void()> action) {
        auto button = gtk_button_new_with_label(title.c_str());
        g_signal_connect_data(button, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto callback = *static_cast<std::function<void()>*>(data);
            callback();
        }), new std::function<void()>(std::move(action)), +[](gpointer data, GClosure*) {
            delete static_cast<std::function<void()>*>(data);
        }, GConnectFlags{});
        gtk_box_append(GTK_BOX(group), button);
        return button;
    }

    GtkWidget* extensionMenu(GtkWidget* parent) {
        auto button = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(button), "In this database");
        gtk_widget_set_visible(button, false);
        gtk_box_append(GTK_BOX(parent), button);
        return button;
    }

    void openInstalledExtension(const std::string& name) {
        if (busy || uri.empty() || std::ranges::find(installedDestinations, name, &ExtensionInsight::Destination::name) == installedDestinations.end()) return;
        if (name == "vector") openVectorLab();
        else if (auto page = ExtensionInsight::page(name)) showExtensionInsight(window, name, std::move(*page));
    }

    void setInstalledExtensions(const std::vector<std::string>& names) {
        auto destinations = ExtensionInsight::destinations(names);
        if (destinations == installedDestinations) return;
        installedDestinations = std::move(destinations);
        for (auto menu : {homeExtensionMenu, explorerExtensionMenu}) {
            auto button = GTK_MENU_BUTTON(menu);
            const bool visible = !installedDestinations.empty();
            gtk_widget_set_visible(menu, visible);
            if (!visible) {
                gtk_menu_button_set_popover(button, nullptr);
                continue;
            }
            auto popover = gtk_popover_new();
            auto list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
            pad(list, 6);
            for (const auto& item : installedDestinations) {
                auto entry = actionButton(list, item.title, [this, popover, name = item.name] {
                    gtk_popover_popdown(GTK_POPOVER(popover));
                    openInstalledExtension(name);
                });
                gtk_widget_add_css_class(entry, "flat");
            }
            gtk_popover_set_child(GTK_POPOVER(popover), list);
            gtk_menu_button_set_popover(button, popover);
        }
    }

    void buildHome() {
        homeConnectionItems.clear();
        homeQueryItems.clear();
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
        gtk_widget_set_halign(body, GTK_ALIGN_CENTER);
        pad(body, 24);
        auto heading = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
        gtk_box_append(GTK_BOX(heading), rowdyArt("01-welcome", 88));
        auto identity = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
        gtk_widget_set_valign(identity, GTK_ALIGN_CENTER);
        auto title = label("Survey Office");
        gtk_widget_add_css_class(title, "title-1");
        homeIdentity = label("");
        gtk_label_set_wrap(GTK_LABEL(homeIdentity), true);
        gtk_box_append(GTK_BOX(identity), title);
        gtk_box_append(GTK_BOX(identity), homeIdentity);
        gtk_box_append(GTK_BOX(heading), identity);
        gtk_widget_set_hexpand(identity, true);
        homeRefresh = actionButton(heading, "Refresh insights", [this] {
            resetHomeSnapshot();
            updateHome();
        });
        gtk_widget_set_valign(homeRefresh, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(body), heading);
        homeFactsLabel = label("");
        gtk_label_set_wrap(GTK_LABEL(homeFactsLabel), true);
        gtk_widget_add_css_class(homeFactsLabel, "dim-label");
        gtk_widget_set_visible(homeFactsLabel, false);
        gtk_box_append(GTK_BOX(body), homeFactsLabel);

        homeRoutes = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
        actionButton(homeRoutes, "Open SQL", [this] {
            switchHome(false);
            if (auto editor = activeEditor()) gtk_widget_grab_focus(editor);
        });
        homeTables = actionButton(homeRoutes, "Browse tables", [this] {
            switchHome(false);
            gtk_widget_grab_focus(explorerSearch);
        });
        actionButton(homeRoutes, "Extensions", [this] { openExtensions(); });
        homeExtensionMenu = extensionMenu(homeRoutes);
        actionButton(homeRoutes, "Activity", [this] { showActivity(false); });
        homeConnections = actionButton(homeRoutes, "Connections", [this] { showConnections(); });
        homeNew = actionButton(homeRoutes, "New connection", [this] { showConnectionEditor(); });
        gtk_widget_add_css_class(homeNew, "suggested-action");
        gtk_box_append(GTK_BOX(body), homeRoutes);
        auto enginesHeading = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_box_append(GTK_BOX(enginesHeading), rowdyArt("02-choose-engine", 40));
        auto enginesTitle = label("Other databases");
        gtk_widget_add_css_class(enginesTitle, "heading");
        gtk_box_append(GTK_BOX(enginesHeading), enginesTitle);
        gtk_box_append(GTK_BOX(body), enginesHeading);
        auto engines = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
        actionButton(engines, "MongoDB", [this] { openMongoWorkspace(); });
        actionButton(engines, "Redis", [this] { openRedisWorkspace(); });
        actionButton(engines, "SQLite", [this] { openSqliteWorkspace(); });
        actionButton(engines, "MySQL and MariaDB", [this] { openMySqlWorkspace(); });
        actionButton(engines, "ArangoDB", [this] { openArangoWorkspace(); });
        actionButton(engines, "Cassandra and ScyllaDB", [this] { openCqlWorkspace(); });
        gtk_box_append(GTK_BOX(body), engines);
        homeInsights = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18);
        gtk_box_set_homogeneous(GTK_BOX(homeInsights), true);
        gtk_widget_set_visible(homeInsights, false);
        gtk_box_append(GTK_BOX(body), homeInsights);

        auto recent = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 20);
        gtk_box_set_homogeneous(GTK_BOX(recent), true);
        auto recentGroup = [&](const char* title, const char* empty) {
            auto group = gtk_box_new(GTK_ORIENTATION_VERTICAL, 7);
            auto heading = label(title);
            gtk_widget_add_css_class(heading, "heading");
            auto list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
            gtk_box_append(GTK_BOX(group), heading);
            gtk_box_append(GTK_BOX(list), label(empty));
            gtk_box_append(GTK_BOX(group), list);
            gtk_box_append(GTK_BOX(recent), group);
            return list;
        };
        homeRecentConnections = recentGroup("Recent connections", "Opened connections will appear here.");
        homeRecentQueries = recentGroup("Recent queries", "Run a query to start your history.");
        gtk_box_append(GTK_BOX(body), recent);
        homePage = scroller(body);
        gtk_stack_add_named(GTK_STACK(mainPages), homePage, "home");
    }

    void updateHome() {
        if (!mainPages || gtk_stack_get_visible_child(GTK_STACK(mainPages)) != homePage) return;
        const bool connected = !uri.empty();
        gtk_widget_set_sensitive(homeRoutes, !busy);
        gtk_widget_set_sensitive(homeInsights, !busy);
        gtk_widget_set_visible(homeRefresh, connected);
        gtk_widget_set_sensitive(homeRefresh, !busy);
        gtk_widget_set_sensitive(homeTables, connected);
        for (auto button : {homeConnections, homeNew}) gtk_widget_set_sensitive(button, profileStoreReady);
        gtk_widget_set_sensitive(homeRecentConnections, !busy && pending.empty());
        gtk_widget_set_sensitive(homeRecentQueries, !busy);
        std::string identity = connected ? gtk_label_get_text(GTK_LABEL(endpoint)) : "Open a PostgreSQL connection to browse your database.";
        if (auto profile = connectedProfile()) identity += " · " + profile->displayName();
        gtk_label_set_text(GTK_LABEL(homeIdentity), identity.c_str());

        std::vector<const SavedConnection*> recent;
        for (const auto& profile : profiles) {
            if (profile.lastConnected) recent.push_back(&profile);
        }
        std::ranges::stable_sort(recent, std::greater{}, &SavedConnection::lastConnected);
        std::vector<std::pair<std::string, std::string>> connections;
        for (auto profile : recent | std::views::take(4))
            connections.emplace_back(profile->id, profile->displayName() + " · " + Database::profileEndpoint(profile->address));
        if (connections != homeConnectionItems) {
            while (auto child = gtk_widget_get_first_child(homeRecentConnections))
                gtk_box_remove(GTK_BOX(homeRecentConnections), child);
            for (const auto& [id, title] : connections) {
                auto button = actionButton(homeRecentConnections, title, [this, id] { prepareSavedConnection(id); });
                auto text = GTK_LABEL(gtk_button_get_child(GTK_BUTTON(button)));
                gtk_label_set_ellipsize(text, PANGO_ELLIPSIZE_END);
            }
            if (connections.empty()) gtk_box_append(GTK_BOX(homeRecentConnections), label("Opened connections will appear here."));
            homeConnectionItems = std::move(connections);
        }

        std::vector<std::string> queries;
        for (const auto& entry : history | std::views::take(5)) queries.push_back(entry.sql);
        if (queries != homeQueryItems) {
            while (auto child = gtk_widget_get_first_child(homeRecentQueries))
                gtk_box_remove(GTK_BOX(homeRecentQueries), child);
            for (const auto& sql : queries) {
                auto button = actionButton(homeRecentQueries, sql, [this, sql] {
                    switchHome(false);
                    addTab(SQLDraft{"From history", sql});
                    gtk_widget_grab_focus(queryTabs.back().editor);
                });
                auto text = GTK_LABEL(gtk_button_get_child(GTK_BUTTON(button)));
                gtk_label_set_single_line_mode(text, true);
                gtk_label_set_ellipsize(text, PANGO_ELLIPSIZE_END);
            }
            if (queries.empty()) gtk_box_append(GTK_BOX(homeRecentQueries), label("Run a query to start your history."));
            homeQueryItems = std::move(queries);
        }

        if (!connected || homeFactsGeneration == homeRequest) return;
        const auto generation = homeRequest;
        homeFactsGeneration = generation;
        auto app = G_APPLICATION(this->app);
        g_application_hold(app);
        std::thread([this, app, generation, address = uri, secret = password, session = tunnel] {
            std::optional<DatabaseHomeSnapshot> snapshot;
            try { snapshot = Database(address, secret).homeSnapshot(); }
            catch (const std::exception&) {}
            struct HomeResponse { Workspace* workspace; GApplication* app; std::uint64_t generation; std::optional<DatabaseHomeSnapshot> snapshot; };
            g_idle_add(+[](gpointer data) -> gboolean {
                std::unique_ptr<HomeResponse> response(static_cast<HomeResponse*>(data));
                auto& home = *response->workspace;
                if (!home.closing && response->generation == home.homeRequest) {
                    if (response->snapshot) home.renderHomeSnapshot(*response->snapshot);
                    else {
                        gtk_label_set_text(GTK_LABEL(home.homeFactsLabel), "Database insights are unavailable.");
                        gtk_widget_set_visible(home.homeFactsLabel, true);
                    }
                }
                g_application_release(response->app);
                return G_SOURCE_REMOVE;
            }, new HomeResponse{this, app, generation, std::move(snapshot)});
        }).detach();
    }

    void resetHomeSnapshot() {
        ++homeRequest;
        gtk_widget_set_visible(homeFactsLabel, false);
        gtk_widget_set_visible(homeInsights, false);
    }

    void renderHomeSnapshot(const DatabaseHomeSnapshot& snapshot) {
        if (snapshot.overview && !snapshot.overview->rows.empty()) {
            const auto& row = snapshot.overview->rows.front();
            if (row.size() == 6) {
                const auto summary = row[3] + " tables · " + row[5] + " extensions · " + row[1] +
                    (row[4] == "0" ? "" : " · " + row[4] + " vector columns") + " · PostgreSQL " + row[2];
                gtk_label_set_text(GTK_LABEL(homeFactsLabel), summary.c_str());
                gtk_widget_set_visible(homeFactsLabel, true);
            }
        }
        while (auto child = gtk_widget_get_first_child(homeInsights)) gtk_box_remove(GTK_BOX(homeInsights), child);
        auto card = [&](const char* title) {
            auto column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
            auto heading = label(title);
            gtk_widget_add_css_class(heading, "heading");
            gtk_box_append(GTK_BOX(column), heading);
            gtk_widget_set_valign(column, GTK_ALIGN_START);
            gtk_box_append(GTK_BOX(homeInsights), column);
            return column;
        };
        auto detail = [](GtkWidget* card, const std::string& text, bool muted = false) {
            auto line = label(text);
            gtk_label_set_max_width_chars(GTK_LABEL(line), 38);
            gtk_label_set_ellipsize(GTK_LABEL(line), PANGO_ELLIPSIZE_END);
            gtk_widget_set_tooltip_text(line, text.c_str());
            if (muted) gtk_widget_add_css_class(line, "dim-label");
            gtk_box_append(GTK_BOX(card), line);
        };
        auto tables = card("Largest tables");
        if (!snapshot.largest) detail(tables, "Table sizes are unavailable.", true);
        else if (snapshot.largest->rows.empty()) detail(tables, "No readable tables.", true);
        else for (const auto& row : snapshot.largest->rows) {
            const auto qualified = row[0] + "." + row[1];
            auto button = actionButton(tables, qualified, [this, schema = row[0], name = row[1]] {
                openHomeTable(schema, name);
            });
            auto title = GTK_LABEL(gtk_button_get_child(GTK_BUTTON(button)));
            gtk_label_set_xalign(title, 0);
            gtk_label_set_ellipsize(title, PANGO_ELLIPSIZE_END);
            gtk_label_set_max_width_chars(title, 38);
            gtk_widget_set_tooltip_text(button, qualified.c_str());
            detail(tables, row[2] + " total · About " + row[3] + " rows", true);
        }
        auto indexes = card("Indexes with zero scans");
        if (!snapshot.idle) detail(indexes, "Index statistics are unavailable.", true);
        else if (snapshot.idle->rows.empty()) detail(indexes, "No matching indexes.", true);
        else {
            if (!snapshot.idle->isNull(0, 4)) detail(indexes, "Statistics reset " + snapshot.idle->rows.front()[4], true);
            for (const auto& row : snapshot.idle->rows) {
                detail(indexes, row[2]);
                detail(indexes, row[0] + "." + row[1] + " · " + row[3], true);
            }
        }
        auto extensions = card("Installed extensions");
        if (!snapshot.extensions) detail(extensions, "Extension details are unavailable.", true);
        else {
            if (snapshot.extensions->rows.empty()) detail(extensions, "No extensions installed.", true);
            for (const auto& row : snapshot.extensions->rows) detail(extensions, row[0] + " · " + row[1]);
            actionButton(extensions, "Manage extensions", [this] { openExtensions(); });
        }
        gtk_widget_set_visible(homeInsights, true);
    }

    void openHomeTable(const std::string& schema, const std::string& name) {
        if (uri.empty() || busy) return;
        auto table = std::ranges::find_if(relations, [&](const Relation& relation) {
            return relation.schema == schema && relation.name == name;
        });
        if (table != relations.end()) {
            switchHome(false);
            openRelationshipTable(*table);
            return;
        }
        const RelationBookmark bookmark{schema, name, RelationSection::rows};
        execute(uri, [bookmark](Database& db) { return db.visibleRelation(bookmark); }, [this](Result result) {
            if (result.rows.empty()) {
                gtk_label_set_text(GTK_LABEL(status), "This table is no longer available to the current role.");
                return;
            }
            const auto& row = result.rows.front();
            switchHome(false);
            openRelationshipTable(Database::catalogueRelation(row));
        });
    }

    void execute(std::string address, std::function<Result(Database&)> action, Completion complete,
                 std::optional<std::string> credential = std::nullopt, std::shared_ptr<SQLCancellation> cancellation = {}) {
        perform(std::move(address), [action = std::move(action), cancellation](const auto& url, const auto& secret) {
            if (cancellation) cancellation->checkpoint();
            Database db(url, secret);
            return cancellation ? db.cancellableOperation(*cancellation, action) : action(db);
        }, std::move(complete), credential.value_or(password), "Reading PostgreSQL…", cancellation);
    }

    void perform(std::string address, std::function<Result(const std::string&, const std::string&)> action,
                 Completion complete, std::string credential, const char* progress = "Reading PostgreSQL…",
                 std::shared_ptr<SQLCancellation> cancellation = {}, SQLDiagnostic diagnose = {},
                 ConnectionDiagnostic reportConnectionFailure = {}) {
        if (busy) return;
        busy = true;
        sqlCancellation = std::move(cancellation);
        cancellingSQL = false;
        updateControls();
        gtk_label_set_text(GTK_LABEL(status), progress);
        g_application_hold(G_APPLICATION(app));
        auto request = new Request{this, std::move(complete), {}, {}, std::move(diagnose), {}, std::move(reportConnectionFailure), {}};
        std::thread([request, address = std::move(address), action = std::move(action),
                     credential = std::move(credential)] {
            try {
                request->result = action(address, credential);
            } catch (const PostgresStatementError& error) {
                request->error = error.what();
                if (request->diagnose) request->statementError = error;
            } catch (const ConnectionProbeFailure& error) {
                request->error = error.what();
                if (request->reportConnectionFailure) request->connectionFailure = error;
            } catch (const std::exception& error) {
                request->error = error.what();
            }
            g_idle_add([](gpointer data) -> gboolean {
                std::unique_ptr<Request> finished(static_cast<Request*>(data));
                auto& self = *finished->workspace;
                self.busy = false;
                self.sqlCancellation.reset();
                self.cancellingSQL = false;
                if (!self.closing) {
                    if (finished->error.empty()) {
                        gtk_label_set_text(GTK_LABEL(self.status), self.sessionModeText());
                        finished->complete(std::move(finished->result));
                    } else {
                        gtk_label_set_text(GTK_LABEL(self.status), finished->error.c_str());
                        if (finished->statementError) finished->diagnose(*finished->statementError);
                        if (finished->reportConnectionFailure) finished->reportConnectionFailure(finished->connectionFailure);
                    }
                    self.updateControls();
                }
                g_application_release(G_APPLICATION(self.app));
                return G_SOURCE_REMOVE;
            }, request);
        }).detach();
    }

    void cancelSQL() {
        auto cancellation = sqlCancellation;
        if (!cancellation || cancellingSQL) return;
        if (!cancellation->request()) {
            sqlCancellation.reset();
            updateControls();
            return;
        }
        cancellingSQL = true;
        updateControls();
        const char* message = "Cancelling SQL…";
        switch (cancellation->kind) {
            case SQLCancellation::Kind::read: message = "Cancelling PostgreSQL read…"; break;
            case SQLCancellation::Kind::stagedChanges: message = "Cancelling staged changes…"; break;
            case SQLCancellation::Kind::extensionChange: message = "Cancelling extension change…"; break;
            case SQLCancellation::Kind::sql: break;
        }
        gtk_label_set_text(GTK_LABEL(status), message);
        g_application_hold(G_APPLICATION(app));
        struct Signal {
            Workspace* workspace;
            std::shared_ptr<SQLCancellation> token;
            bool sent = false, failed = false;
        };
        auto signal = new Signal{this, cancellation};
        std::thread([signal, address = uri, credential = password] {
            try { signal->sent = Database::cancel(*signal->token, address, credential); }
            catch (const std::exception&) { signal->failed = true; }
            g_idle_add(+[](gpointer data) -> gboolean {
                std::unique_ptr<Signal> signal(static_cast<Signal*>(data));
                auto& self = *signal->workspace;
                if (!self.closing && self.sqlCancellation == signal->token && !signal->sent) {
                    gtk_label_set_text(GTK_LABEL(self.status), signal->failed ?
                        "Could not interrupt PostgreSQL. The run will stop at the next statement boundary." :
                        "Waiting for PostgreSQL to stop at the next statement boundary…");
                }
                g_application_release(G_APPLICATION(self.app));
                return G_SOURCE_REMOVE;
            }, signal);
        }).detach();
    }

    void show(Result result, std::optional<Relation> browsed = std::nullopt, std::optional<Relation> inspected = std::nullopt) {
        gtk_widget_set_visible(planHost, false);
        while (auto child = gtk_widget_get_first_child(planHost))
            gtk_box_remove(GTK_BOX(planHost), child);
        gtk_widget_set_visible(rowPreview, true);
        displayedQueryEditor = nullptr;
        const bool resetOptions = displayed.columns != result.columns;
        displayed = std::move(result);
        gtk_widget_set_visible(resultPicker, false);
        gtk_widget_set_visible(closePlan, false);
        inspectedRelation = inspected ? std::move(inspected) : browsed;
        resultRelation = std::move(browsed);
        selectedRow = noRow;
        checkedRows.clear();
        if (resetOptions) {
            gridOptions = {};
            resultColumnWidths.clear();
            gtk_editable_set_text(GTK_EDITABLE(gridSearch), "");
        }
        renderResult();
        auto message = displayed.columns.empty() ? std::string("Statement completed")
            : std::to_string(displayed.rows.size()) + (displayed.truncated ? "+ rows · preview limited" : " rows");
        gtk_label_set_text(GTK_LABEL(status), (message + "  ·  Read-only").c_str());
    }

    int defaultResultColumnWidth(size_t column) const {
        return std::clamp(static_cast<int>(g_utf8_strlen(displayed.columns[column].c_str(), -1)) * 8 + 70, 140, 260);
    }

    int resultColumnWidth(size_t column) const {
        if (auto width = resultColumnWidths.find(column); width != resultColumnWidths.end()) return width->second;
        return defaultResultColumnWidth(column);
    }

    void resizeResultColumn(size_t column, GtkWidget* columnHeader, int width) {
        resultColumnWidths[column] = std::clamp(width, 80, 800);
        gtk_widget_set_size_request(columnHeader, resultColumnWidths[column], -1);
    }

    GtkWidget* resultHeader(size_t column) {
        auto filter = gridOptions.filters.find(column);
        bool sorted = gridOptions.sort && gridOptions.sort->column == column;
        auto heading = displayed.columns[column];
        if (sorted) heading += gridOptions.sort->descending ? " ↓" : " ↑";
        if (filter != gridOptions.filters.end()) heading += " •";
        auto strip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_set_size_request(strip, resultColumnWidth(column), -1);
        auto header = gtk_menu_button_new();
        auto title = label(heading);
        gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars(GTK_LABEL(title), 0);
        gtk_menu_button_set_child(GTK_MENU_BUTTON(header), title);
        gtk_widget_set_hexpand(header, true);
        gtk_widget_add_css_class(header, "flat");
        gtk_widget_add_css_class(header, "column-heading");
        gtk_widget_set_tooltip_text(header, "Sort or filter this column");
        gtk_box_append(GTK_BOX(strip), header);
        auto grip = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
        gtk_widget_set_size_request(grip, 9, -1);
        gtk_widget_set_focusable(grip, true);
        gtk_widget_set_cursor_from_name(grip, "col-resize");
        gtk_widget_set_tooltip_text(grip, "Drag to resize, or use the arrow keys when focused");
        const auto accessibleName = "Resize column " + displayed.columns[column];
        gtk_accessible_update_property(GTK_ACCESSIBLE(grip), GTK_ACCESSIBLE_PROPERTY_LABEL, accessibleName.c_str(), -1);
        gtk_box_append(GTK_BOX(strip), grip);
        struct Resize { Workspace* workspace; GtkWidget* header; GtkWidget* grip; size_t column; int start = 0; };
        auto resize = new Resize{this, strip, grip, column};
        g_object_set_data_full(G_OBJECT(grip), "column-resize", resize, +[](gpointer data) { delete static_cast<Resize*>(data); });
        auto drag = gtk_gesture_drag_new();
        gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(drag), GDK_BUTTON_PRIMARY);
        gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(drag), GTK_PHASE_CAPTURE);
        g_signal_connect(drag, "drag-begin", G_CALLBACK(+[](GtkGestureDrag* drag, double x, double, gpointer data) {
            auto resize = static_cast<Resize*>(data);
            resize->start = 0;
            const auto edge = gtk_widget_get_width(resize->header) - gtk_widget_get_width(resize->grip);
            if (x < edge) {
                gtk_gesture_set_state(GTK_GESTURE(drag), GTK_EVENT_SEQUENCE_DENIED);
                return;
            }
            gtk_gesture_set_state(GTK_GESTURE(drag), GTK_EVENT_SEQUENCE_CLAIMED);
            resize->start = resize->workspace->resultColumnWidth(resize->column);
        }), resize);
        g_signal_connect(drag, "drag-update", G_CALLBACK(+[](GtkGestureDrag*, double x, double, gpointer data) {
            auto resize = static_cast<Resize*>(data);
            if (resize->start == 0) return;
            resize->workspace->resizeResultColumn(resize->column, resize->header, resize->start + std::lround(x));
        }), resize);
        gtk_widget_add_controller(strip, GTK_EVENT_CONTROLLER(drag));
        auto keys = gtk_event_controller_key_new();
        g_signal_connect(keys, "key-pressed", G_CALLBACK(+[](GtkEventControllerKey*, guint key, guint, GdkModifierType, gpointer data) -> gboolean {
            if (key != GDK_KEY_Left && key != GDK_KEY_Right) return false;
            auto resize = static_cast<Resize*>(data);
            const auto width = resize->workspace->resultColumnWidth(resize->column);
            resize->workspace->resizeResultColumn(resize->column, resize->header, width + (key == GDK_KEY_Left ? -16 : 16));
            return true;
        }), resize);
        gtk_widget_add_controller(grip, keys);

        auto popover = gtk_popover_new();
        auto actions = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        pad(actions, 8);
        gtk_popover_set_child(GTK_POPOVER(popover), actions);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(header), popover);
        auto columnFilter = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(columnFilter), "Contains, =exact, or @NULL");
        gtk_accessible_update_property(GTK_ACCESSIBLE(columnFilter), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       "Column filter", -1);
        if (filter != gridOptions.filters.end()) gtk_editable_set_text(GTK_EDITABLE(columnFilter), filter->second.c_str());
        struct Action { Workspace* workspace; GtkWidget* entry; size_t column; };
        auto action = new Action{this, columnFilter, column};
        g_object_set_data_full(G_OBJECT(actions), "column-actions", action, +[](gpointer data) {
            delete static_cast<Action*>(data);
        });
        for (int mode = 0; mode < (sorted ? 3 : 2); ++mode) {
            constexpr std::array names{"Sort ascending", "Sort descending", "Clear sort"};
            auto button = gtk_button_new_with_label(names[mode]);
            g_object_set_data(G_OBJECT(button), "sort-mode", GINT_TO_POINTER(mode));
            g_signal_connect(button, "clicked", G_CALLBACK((+[](GtkButton* button, gpointer data) {
                const auto action = *static_cast<Action*>(data);
                const auto mode = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "sort-mode"));
                if (mode == 2) action.workspace->gridOptions.sort.reset();
                else action.workspace->gridOptions.sort = ResultGridOptions::Sort{action.column, mode == 1};
                action.workspace->renderResult();
            })), action);
            gtk_box_append(GTK_BOX(actions), button);
        }
        gtk_box_append(GTK_BOX(actions), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
        gtk_box_append(GTK_BOX(actions), columnFilter);
        auto apply = gtk_button_new_with_label("Apply filter");
        gtk_box_append(GTK_BOX(actions), apply);
        actionButton(actions, "Reset width", [this, column, strip] {
            resultColumnWidths.erase(column);
            gtk_widget_set_size_request(strip, defaultResultColumnWidth(column), -1);
        });
        auto applyFilter = +[](GtkWidget*, gpointer data) {
            const auto action = *static_cast<Action*>(data);
            std::string value = gtk_editable_get_text(GTK_EDITABLE(action.entry));
            if (value.empty()) action.workspace->gridOptions.filters.erase(action.column);
            else action.workspace->gridOptions.filters[action.column] = std::move(value);
            action.workspace->renderResult();
        };
        g_signal_connect(apply, "clicked", G_CALLBACK(applyFilter), action);
        g_signal_connect(columnFilter, "activate", G_CALLBACK(applyFilter), action);
        return strip;
    }

    void renderResult() {
        closeCellMenu();
        visibleResultRows = gridOptions.visibleRows(displayed);
        if (std::find(visibleResultRows.begin(), visibleResultRows.end(), selectedRow) == visibleResultRows.end())
            selectedRow = noRow;
        const std::set<size_t> visible(visibleResultRows.begin(), visibleResultRows.end());
        std::erase_if(checkedRows, [&](size_t row) { return !visible.contains(row); });
        auto count = std::to_string(visibleResultRows.size()) + " of " + std::to_string(displayed.rows.size()) + " loaded rows";
        gtk_label_set_text(GTK_LABEL(gridSummary), count.c_str());
        const auto& data = displayed;
        auto grid = gtk_grid_new();
        gtk_widget_set_halign(grid, GTK_ALIGN_START);
        gtk_widget_add_css_class(grid, "result");
        if (!data.columns.empty()) gtk_grid_attach(GTK_GRID(grid), label("Select"), 0, 0, 1, 1);
        for (size_t column = 0; column < data.columns.size(); ++column) {
            auto header = resultHeader(column);
            gtk_grid_attach(GTK_GRID(grid), header, static_cast<int>(column) + resultGridFirstDataColumn, 0, 1, 1);
        }
        if (visibleResultRows.empty() && !data.rows.empty())
            gtk_grid_attach(GTK_GRID(grid), label("No loaded rows match these filters."), 0, 1,
                            static_cast<int>(data.columns.size()) + resultGridFirstDataColumn, 1);
        for (size_t index = 0; index < visibleResultRows.size(); ++index) {
            const auto row = visibleResultRows[index];
            auto check = gtk_check_button_new();
            auto description = "Select row " + std::to_string(row + 1);
            gtk_accessible_update_property(GTK_ACCESSIBLE(check), GTK_ACCESSIBLE_PROPERTY_LABEL, description.c_str(), -1);
            gtk_widget_set_tooltip_text(check, description.c_str());
            gtk_check_button_set_active(GTK_CHECK_BUTTON(check), checkedRows.contains(row));
            g_object_set_data(G_OBJECT(check), "row", GUINT_TO_POINTER(row));
            g_signal_connect(check, "toggled", G_CALLBACK(+[](GtkCheckButton* button, gpointer data) {
                auto self = static_cast<Workspace*>(data);
                const auto row = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button), "row"));
                if (gtk_check_button_get_active(button)) self->checkedRows.insert(row);
                else self->checkedRows.erase(row);
                self->updateControls();
            }), this);
            gtk_grid_attach(GTK_GRID(grid), check, 0, static_cast<int>(index + 1), 1, 1);
            auto select = gtk_button_new_with_label(std::to_string(row + 1).c_str());
            g_object_set_data(G_OBJECT(select), "row", GUINT_TO_POINTER(row));
            g_signal_connect(select, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer context) {
                auto self = static_cast<Workspace*>(context);
                self->selectedRow = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button), "row"));
                self->showInspector(self->selectedRow);
                self->updateControls();
            }), this);
            gtk_grid_attach(GTK_GRID(grid), select, resultGridFirstDataColumn - 1, static_cast<int>(index + 1), 1, 1);
            for (size_t column = 0; column < data.rows[row].size(); ++column) {
                const auto empty = data.isNull(row, column);
                auto cell = label(empty ? "∅" : data.rows[row][column]);
                gtk_label_set_ellipsize(GTK_LABEL(cell), PANGO_ELLIPSIZE_END);
                gtk_label_set_max_width_chars(GTK_LABEL(cell), 0);
                gtk_label_set_selectable(GTK_LABEL(cell), true);
                g_object_set_data(G_OBJECT(cell), "result-cell-row", GUINT_TO_POINTER(row + 1));
                g_object_set_data(G_OBJECT(cell), "result-cell-column", GUINT_TO_POINTER(column + 1));
                gtk_widget_set_tooltip_text(cell, empty ? "SQL NULL" : data.rows[row][column].c_str());
                gtk_grid_attach(GTK_GRID(grid), cell, static_cast<int>(column) + resultGridFirstDataColumn, static_cast<int>(index + 1), 1, 1);
            }
        }
        auto cellClicks = gtk_gesture_click_new();
        gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(cellClicks), 0);
        gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(cellClicks), GTK_PHASE_CAPTURE);
        g_signal_connect(cellClicks, "pressed", G_CALLBACK(+[](GtkGestureClick* click, int count, double x, double y, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            if (self->busy) return;
            const auto button = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(click));
            if (button != GDK_BUTTON_SECONDARY && !(button == GDK_BUTTON_PRIMARY && count == 2)) return;
            auto grid = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(click));
            auto cell = gtk_widget_pick(grid, x, y, GTK_PICK_DEFAULT);
            while (cell && cell != grid && !g_object_get_data(G_OBJECT(cell), "result-cell-row"))
                cell = gtk_widget_get_parent(cell);
            if (!cell || cell == grid) return;
            const auto row = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(cell), "result-cell-row")) - 1;
            const auto column = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(cell), "result-cell-column")) - 1;
            gtk_gesture_set_state(GTK_GESTURE(click), GTK_EVENT_SEQUENCE_CLAIMED);
            if (button == GDK_BUTTON_PRIMARY) self->inspectResultCell(row, column);
            else {
                graphene_point_t nearCell;
                graphene_point_t target;
                graphene_point_init(&nearCell, x, y);
                if (gtk_widget_compute_point(grid, self->output, &nearCell, &target))
                    self->showCellMenu(row, column, target.x, target.y);
            }
        }), this);
        gtk_widget_add_controller(grid, GTK_EVENT_CONTROLLER(cellClicks));
        if (auto previous = gtk_widget_get_first_child(output))
            gtk_box_remove(GTK_BOX(output), previous);
        gtk_box_append(GTK_BOX(output), scroller(grid));
        showInspector(selectedRow);
        updateControls();
    }

    void closeCellMenu() {
        auto menu = std::exchange(cellMenu, nullptr);
        if (!menu) return;
        gtk_popover_popdown(GTK_POPOVER(menu));
        gtk_widget_unparent(menu);
    }

    void showCellMenu(size_t row, size_t column, int x, int y) {
        closeCellMenu();
        cellMenu = gtk_popover_new();
        gtk_widget_set_parent(cellMenu, output);
        GdkRectangle anchor{x, y, 1, 1};
        gtk_popover_set_pointing_to(GTK_POPOVER(cellMenu), &anchor);
        auto actions = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_popover_set_child(GTK_POPOVER(cellMenu), actions);
        g_signal_connect(cellMenu, "closed", G_CALLBACK(+[](GtkPopover* menu, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            if (self->cellMenu != GTK_WIDGET(menu)) return;
            self->cellMenu = nullptr;
            gtk_widget_unparent(GTK_WIDGET(menu));
        }), this);
        actionButton(actions, "Inspect cell", [this, row, column] {
            closeCellMenu();
            inspectResultCell(row, column);
        });
        actionButton(actions, "Copy cell", [this, row, column] {
            closeCellMenu();
            copyResultCell(displayed.isNull(row, column) ? "NULL" : displayed.rows[row][column]);
        });
        actionButton(actions, "Filter to this value", [this, row, column] {
            closeCellMenu();
            gridOptions.filters[column] = displayed.isNull(row, column) ? "@NULL" : "=" + displayed.rows[row][column];
            renderResult();
        });
        if (resultRelation) actionButton(actions, "Follow foreign key…", [this, row, column] {
            closeCellMenu();
            openReferences(row, displayed.columns[column]);
        });
        gtk_popover_popup(GTK_POPOVER(cellMenu));
    }

    void copyResultCell(const std::string& value) {
        gdk_clipboard_set_text(gtk_widget_get_clipboard(window), value.c_str());
        gtk_label_set_text(GTK_LABEL(status), "Cell value copied.");
    }

    GtkWidget* inspectResultCell(size_t row, size_t column) {
        if (row >= displayed.rows.size() || column >= displayed.rows[row].size()) return nullptr;
        return presentCellInspector(GTK_WINDOW(window), displayed.columns[column],
            displayed.isNull(row, column) ? std::nullopt : std::optional{displayed.rows[row][column]},
            [this](const std::string& raw) { copyResultCell(raw); });
    }

    void showInspector(size_t row) {
        while (auto child = gtk_widget_get_first_child(inspector))
            gtk_box_remove(GTK_BOX(inspector), child);
        gtk_box_append(GTK_BOX(inspector), label("Row inspector"));
        gtk_box_append(GTK_BOX(inspector), label(writeEnabled() ? "Row changes require review" : "Write actions are disabled"));
        if (row >= displayed.rows.size()) {
            gtk_box_append(GTK_BOX(inspector), label("Select a row to inspect its values."));
            return;
        }
        auto copy = actionButton(inspector, "Copy row as JSON", [this] { copySelectedRow(); });
        gtk_widget_set_sensitive(copy, !busy);
        if (resultRelation) {
            auto references = gtk_button_new_with_label("Follow foreign key…");
            gtk_widget_set_sensitive(references, !busy);
            g_signal_connect_swapped(references, "clicked", G_CALLBACK(+[](Workspace* self) {
                self->openReferences();
            }), this);
            gtk_box_append(GTK_BOX(inspector), references);
        }
        for (size_t column = 0; column < displayed.columns.size(); ++column) {
            gtk_box_append(GTK_BOX(inspector), label(displayed.columns[column]));
            auto value = label(displayed.isNull(row, column) ? "SQL NULL" : displayed.rows[row][column]);
            gtk_label_set_wrap(GTK_LABEL(value), true);
            gtk_label_set_wrap_mode(GTK_LABEL(value), PANGO_WRAP_WORD_CHAR);
            gtk_label_set_selectable(GTK_LABEL(value), true);
            gtk_box_append(GTK_BOX(inspector), value);
            gtk_box_append(GTK_BOX(inspector), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
        }
    }

    RelationSection selectedTableSection() const {
        if (selection >= 0 && lastRelation) {
            const auto& relation = relations.at(static_cast<size_t>(selection));
            if (relation.schema == lastRelation->schema && relation.name == lastRelation->name)
                return lastRelation->section;
        }
        return RelationSection::rows;
    }

    bool canRefreshTableView() const {
        return !busy && !uri.empty() && selection >= 0 &&
            (selectedTableSection() != RelationSection::rows || pending.empty());
    }

    void refreshTableView() {
        if (!canRefreshTableView()) return;
        switchHome(false);
        inspect(selectedTableSection());
    }

    void inspect(RelationSection page, std::optional<size_t> requestedPage = {}) {
        if (busy || selection < 0) return;
        auto relation = relations.at(static_cast<size_t>(selection));
        const bool browsing = page == RelationSection::rows;
        const auto index = requestedPage.value_or(resultRelation == relation ? tablePage : 0);
        execute(uri, [relation, page, browsing, index](Database& db) {
            return browsing ? db.browse(relation, index) : db.inspect(relation, page);
        }, [this, relation, page, browsing, index](Result result) {
            gtk_label_set_text(GTK_LABEL(title), (relation.schema + " / " + relation.name + " · " +
                relationTitles[static_cast<int>(page)]).c_str());
            if (browsing) tablePage = index;
            show(std::move(result), browsing ? std::optional(relation) : std::nullopt, relation);
            if (browsing) {
                auto text = "Page " + std::to_string(index + 1) + " · " + std::to_string(displayed.rows.size()) +
                    " rows · " + (relation.keyed ? "primary-key order" : "page order can vary");
                gtk_label_set_text(GTK_LABEL(pageSummary), text.c_str());
                gtk_label_set_text(GTK_LABEL(status), sessionModeText());
            }
            auto bookmark = RelationBookmark{relation.schema, relation.name, page};
            if (lastRelation != bookmark || lastOutput != WorkspaceOutput::table) {
                lastOutput = WorkspaceOutput::table;
                lastRelation = std::move(bookmark);
                if (!activeProfile.empty()) queueSave();
            }
        }, std::nullopt, std::make_shared<SQLCancellation>(SQLCancellation::Kind::read));
    }

    void open() {
        if (busy || !pending.empty()) return;
        std::string address = gtk_editable_get_text(GTK_EDITABLE(entry));
        if (address.empty()) return;
        std::string entered = gtk_editable_get_text(GTK_EDITABLE(passwordEntry));
        auto selected = selectedConnection();
        const auto profile = selected && selected->address == address ? std::optional(*selected) : std::nullopt;
        const bool savedRoute = profile && profile->acceptsRoute(configuredSsh);
        if (entered.empty() && savedRoute && retryPassword.contains(profile->id)) {
            gtk_label_set_text(GTK_LABEL(status), "Enter a password to retry this connection.");
            gtk_widget_grab_focus(passwordEntry);
            return;
        }
        if (entered.empty()) entered = sessionProfilePasswords.password(profile ? &*profile : nullptr, address, configuredSsh);
        auto passwordKey = profile && profile->acceptsRoute(configuredSsh) && profile->rememberPassword
            ? profile->passwordKey() : "";
        auto prepared = std::make_shared<PreparedConnection>();
        const auto config = configuredSsh;
        const auto sshSecret = enteredSshSecret;
        const auto storedSshId = profile ? rememberedSshProfile(&*profile, profile->id, config) : "";
        perform(address, [passwordKey, prepared, config, sshSecret, storedSshId](const auto& address, const auto& entered) {
                *prepared = prepareConnection(address, entered, passwordKey, config, sshSecret, storedSshId);
                return Result{};
            }, [this, address, profile, prepared](Result) {
                finishConnecting(address, profile ? &*profile : nullptr, std::move(*prepared));
            }, std::move(entered), "Connecting to PostgreSQL…", {}, {},
            [this, id = savedRoute ? profile->id : std::string{}](const auto& failure) {
                if (!id.empty()) {
                    connectionFailures[id] = failure ? std::string(failure->headline()) + ". " + failure->advice() :
                        "Could not open the saved connection. Review its endpoint settings.";
                    if (failure && failure->stage == ConnectionProbeFailure::Stage::signIn) retryPassword.insert(id);
                }
                if (!uri.empty()) {
                    const auto message = std::string(gtk_label_get_text(GTK_LABEL(status))) + "\nThe active PostgreSQL session is still open.";
                    gtk_label_set_text(GTK_LABEL(status), message.c_str());
                }
            });
    }

    struct ConnectionTransport {
        std::string address, secret;
        std::optional<SshSettings> settings;
        std::shared_ptr<SshTunnel> tunnel;
    };

    struct PreparedConnection {
        Result catalogue;
        std::vector<std::string> extensions;
        std::string credential;
        ConnectionTransport transport;
    };

    static PreparedConnection prepareConnection(const std::string& address, const std::string& entered, const std::string& passwordKey,
                                                 const std::optional<SshSettings>& config, const std::string& sshSecret,
                                                 const std::string& storedSshId) {
        auto credential = checkedProfileCredential(address, entered, passwordKey);
        auto transport = checkedConnectTransport(address, config, sshSecret, storedSshId);
        std::vector<std::string> extensions;
        auto catalogue = Database(transport.address, credential).workspaceCatalogue(extensions);
        return {std::move(catalogue), std::move(extensions), std::move(credential), std::move(transport)};
    }

    void finishConnecting(const std::string& address, const SavedConnection* profile, PreparedConnection prepared, bool recordRecent = true) {
        const auto id = profile ? profile->id : std::string{};
        const bool switched = activeProfile != id;
        if (switched) flushDrafts();
        auto& transport = prepared.transport;
        const auto reviewedWrites = profile && profile->allowsReviewedWrites(transport.settings);
        sourceUri = address;
        uri = std::move(transport.address);
        resetHomeSnapshot();
        setInstalledExtensions(prepared.extensions);
        tunnel = std::move(transport.tunnel);
        connectedSsh = std::move(transport.settings);
        activeProfileSettings = profile && profile->address == address && profile->acceptsRoute(connectedSsh) ?
            std::optional(*profile) : std::nullopt;
        if (activeProfileSettings) { connectionFailures.erase(id); retryPassword.erase(id); }
        configuredSsh = connectedSsh;
        sessionSshSecret = std::move(transport.secret);
        enteredSshSecret.clear();
        activeProduction = profile && profile->production;
        password = std::move(prepared.credential);
        if (profile && profile->acceptsRoute(connectedSsh))
            sessionProfilePasswords.remember(password, *profile, address, connectedSsh);
        gtk_label_set_text(GTK_LABEL(endpoint), (prepared.catalogue.connectionLabel + (tunnel ? " · SSH" : "")).c_str());
        gtk_editable_set_text(GTK_EDITABLE(passwordEntry), "");
        if (!profile) gtk_editable_set_text(GTK_EDITABLE(entry), "");
        clearResults();
        gtk_check_button_set_active(GTK_CHECK_BUTTON(readOnlySQL), !reviewedWrites);
        gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), reviewedWrites);
        gtk_editable_set_text(GTK_EDITABLE(explorerSearch), "");
        fillRelations(prepared.catalogue);
        gtk_label_set_text(GTK_LABEL(title), "Select a relation or run SQL");
        auto message = std::string(reviewedWrites ? "PostgreSQL · Writes require review" : "PostgreSQL · Read-only");
        if (prepared.catalogue.truncated) message += " · Showing the first 2,000 relations";
        if (prepared.catalogue.rows.empty()) message += " · No readable tables or views for this role";
        gtk_label_set_text(GTK_LABEL(status), message.c_str());
        if (profile && recordRecent) rememberConnected(id);
        if (switched) restoreDrafts(id);
        if (!profile) lastRelation.reset();
        else resumeWorkspaceOutput();
    }

    static std::string rememberedSshProfile(const SavedConnection* profile, const std::string& id,
                                           const std::optional<SshSettings>& settings) {
        if (id.empty() || !profile || !profile->ssh || !settings || !profile->ssh->rememberSecret) return {};
        const auto& saved = *profile->ssh;
        return settings->matchesAuthentication(saved) ? (profile->sshSecretId.empty() ? id : profile->sshSecretId) : "";
    }

    static ConnectionTransport connectTransport(const std::string& address, std::optional<SshSettings> settings,
                                                std::string secret, const std::string& rememberedId) {
        if (!settings) return {address, {}, std::nullopt, {}};
        if (secret.empty() && !rememberedId.empty()) {
            auto saved = ProfilePasswords::read(rememberedId + ":ssh");
            if (!saved || saved->empty()) throw std::runtime_error("Enter the SSH password or passphrase. Its desktop keyring item is missing.");
            secret = std::move(*saved);
        }
        const auto target = Database::tunnelTarget(address);
        auto tunnel = SshTunnel::open(*settings, secret, target.destination, target.port);
        settings->hostKey = tunnel->recordedKey();
        return {Database::tunneledAddress(address, tunnel->port()), std::move(secret), std::move(settings), std::move(tunnel)};
    }

    static std::string profileCredential(const std::string& address, const std::string& entered, const std::string& rememberedId) {
        auto credential = entered.empty() ? Database::urlPassword(address) : entered;
        if (!credential.empty() || rememberedId.empty()) return credential;
        auto saved = ProfilePasswords::read(rememberedId);
        if (!saved || saved->empty())
            throw std::runtime_error("Enter a password. This profile's desktop keyring item is missing.");
        return std::move(*saved);
    }

    static std::string checkedProfileCredential(const std::string& address, const std::string& entered,
                                                const std::string& rememberedId) {
        try { return profileCredential(address, entered, rememberedId); }
        catch (const std::exception& error) { throw ConnectionProbeFailure(ConnectionProbeFailure::Stage::signIn, error.what()); }
    }

    static ConnectionTransport checkedConnectTransport(const std::string& address, const std::optional<SshSettings>& config,
                                                        const std::string& secret, const std::string& rememberedId) {
        try { return connectTransport(address, config, secret, rememberedId); }
        catch (const std::exception& error) { throw ConnectionProbeFailure(ConnectionProbeFailure::Stage::ssh, error.what()); }
    }

    void testConnection() {
        if (busy) return;
        std::string address = gtk_editable_get_text(GTK_EDITABLE(entry));
        if (address.empty()) {
            gtk_label_set_text(GTK_LABEL(profileNotice), "Enter a PostgreSQL connection URL.");
            return;
        }
        auto selected = selectedConnection();
        std::string storedId = selected && selected->acceptsRoute(configuredSsh) && selected->rememberPassword &&
            selected->address == address ? selected->passwordKey() : "";
        std::string sshId = selected && selected->address == address ? selected->id : "";
        auto storedSshId = rememberedSshProfile(selected, sshId, configuredSsh);
        std::string entered = gtk_editable_get_text(GTK_EDITABLE(passwordEntry));
        if (entered.empty()) entered = sessionProfilePasswords.password(selected, address, configuredSsh);
        auto transport = std::make_shared<ConnectionTransport>();
        gtk_menu_button_popdown(GTK_MENU_BUTTON(profileSave));
        perform(address, [storedId, storedSshId, transport, config = configuredSsh, secret = enteredSshSecret](const auto& address, const auto& entered) {
            *transport = connectTransport(address, config, secret, storedSshId);
            return Database(transport->address, profileCredential(address, entered, storedId)).query("SELECT current_user", 1);
        }, [this, transport](Result result) {
            auto actor = result.rows.empty() ? "unknown" : result.rows.front().front();
            if (transport->settings) configuredSsh = transport->settings;
            gtk_label_set_text(GTK_LABEL(status), ("Connected to " + result.connectionLabel + " as " + actor +
                (transport->settings ? " through SSH." : ".")).c_str());
        }, std::move(entered), "Testing PostgreSQL connection…");
    }

    void fillRelations(const Result& result) {
        selection = -1;
        relations.clear();
        while (auto child = gtk_list_box_get_row_at_index(GTK_LIST_BOX(objects), 0))
            gtk_list_box_remove(GTK_LIST_BOX(objects), GTK_WIDGET(child));
        for (const auto& row : result.rows) {
            relations.push_back(Database::catalogueRelation(row));
            insertExplorerRow(relations.back());
        }
    }

    void insertExplorerRow(const Relation& relation, int position = -1) {
        auto row = gtk_list_box_row_new();
        auto name = label(relation.name);
        pad(name, 7);
        gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), name);
        g_object_set_data_full(G_OBJECT(row), "schema", g_strdup(relation.schema.c_str()), g_free);
        const auto qualified = relation.schema + "." + relation.name;
        g_object_set_data_full(G_OBJECT(row), "qualified-name", g_strdup(qualified.c_str()), g_free);
        gtk_widget_set_tooltip_text(row, qualified.c_str());
        gtk_accessible_update_property(GTK_ACCESSIBLE(row), GTK_ACCESSIBLE_PROPERTY_LABEL, qualified.c_str(), -1);
        gtk_list_box_insert(GTK_LIST_BOX(objects), row, position);
    }

    void refreshSchema(std::string committed = {}) {
        if (busy || uri.empty()) return;
        const auto selected = selection < 0 ? std::nullopt : std::optional(relations.at(selection));
        std::vector<Relation> targets;
        if (selected) targets.push_back(*selected);
        if (inspectedRelation && inspectedRelation != selected) targets.push_back(*inspectedRelation);
        for (const auto& change : pending)
            if (std::ranges::find(targets, change.relation) == targets.end()) targets.push_back(change.relation);
        auto extensions = std::make_shared<std::vector<std::string>>();
        auto cancellation = std::make_shared<SQLCancellation>(SQLCancellation::Kind::read);
        auto progress = committed.empty() ? std::string("Refreshing schema…") : committed + " Refreshing schema…";
        perform(uri, [extensions, targets = std::move(targets), cancellation, committed](const auto& address, const auto& credential) {
            try {
                cancellation->checkpoint();
                Database db(address, credential);
                return db.cancellableOperation(*cancellation, [&](Database& database) { return database.workspaceCatalogue(*extensions, targets); });
            } catch (const std::exception& error) {
                if (committed.empty()) throw;
                throw std::runtime_error(committed + " Schema refresh did not finish. " + error.what());
            }
        }, [this, selected, extensions, committed](Result catalogue) {
            setInstalledExtensions(*extensions);
            fillRelations(catalogue);
            if (selected) {
                auto current = std::ranges::find_if(relations, [&](const Relation& relation) {
                    return relation.schema == selected->schema && relation.name == selected->name;
                });
                if (current != relations.end()) {
                    restoringRelationSelection = true;
                    gtk_list_box_select_row(GTK_LIST_BOX(objects), gtk_list_box_get_row_at_index(GTK_LIST_BOX(objects), current - relations.begin()));
                    restoringRelationSelection = false;
                }
            }
            const bool invalidated = inspectedRelation && std::ranges::find(relations, *inspectedRelation) == relations.end();
            if (invalidated) {
                show({});
                gtk_label_set_text(GTK_LABEL(title), "Select a relation or run SQL");
            }
            auto message = catalogue.truncated ? std::string("Schema refreshed · Preview limited") :
                "Schema refreshed · " + std::to_string(relations.size()) + (relations.size() == 1 ? " relation" : " relations");
            if (invalidated) message += " · The inspected relation changed or is no longer readable";
            if (!committed.empty()) message = committed + " " + message;
            gtk_label_set_text(GTK_LABEL(status), message.c_str());
        }, password, progress.c_str(), cancellation);
    }

    void clearResults() {
        displayedQueryEditor = nullptr;
        closeCellMenu();
        if (auto previous = gtk_widget_get_first_child(output))
            gtk_box_remove(GTK_BOX(output), previous);
        displayed = {};
        gridOptions = {};
        resultColumnWidths.clear();
        visibleResultRows.clear();
        gtk_editable_set_text(GTK_EDITABLE(gridSearch), "");
        resultRelation.reset();
        inspectedRelation.reset();
        selectedRow = noRow;
        checkedRows.clear();
        gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), false);
        for (auto& tab : queryTabs) {
            tab.result = {};
            tab.plans.clear();
            tab.selectedPlan.reset();
            tab.selectedResult = 0;
            tab.heading = "Query results";
            tab.batch.clear();
        }
        gtk_widget_set_visible(resultPicker, false);
        showInspector(selectedRow);
        selection = -1;
        relations.clear();
        while (auto child = gtk_list_box_get_row_at_index(GTK_LIST_BOX(objects), 0))
            gtk_list_box_remove(GTK_LIST_BOX(objects), GTK_WIDGET(child));
    }

    void disconnect() {
        if (busy || !pending.empty()) return;
        flushDrafts();
        uri.clear();
        resetHomeSnapshot();
        setInstalledExtensions({});
        sourceUri.clear();
        tunnel.reset();
        connectedSsh.reset();
        activeProfileSettings.reset();
        sessionSshSecret.clear();
        enteredSshSecret.clear();
        activeProduction = false;
        password.clear();
        gtk_check_button_set_active(GTK_CHECK_BUTTON(readOnlySQL), true);
        gtk_editable_set_text(GTK_EDITABLE(passwordEntry), "");
        clearResults();
        gtk_label_set_text(GTK_LABEL(endpoint), "");
        gtk_label_set_text(GTK_LABEL(title), "Connect to PostgreSQL");
        gtk_label_set_text(GTK_LABEL(status), "Disconnected");
        updateControls();
    }

    void rememberWorkspaceOutput(WorkspaceOutput output) {
        if (activeProfile.empty() || uri.empty() || lastOutput == output) return;
        lastOutput = output;
        queueSave();
    }

    void showTab(size_t index, bool remember = true) {
        if (restoring || index >= queryTabs.size()) return;
        if (remember) rememberWorkspaceOutput(WorkspaceOutput::query);
        auto& tab = queryTabs[index];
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
        g_signal_connect(buffer, "changed", G_CALLBACK(+[](GtkTextBuffer* buffer, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            self->refreshSQLCaret(buffer);
            self->queueSave();
        }), this);
        g_signal_connect(buffer, "mark-set", G_CALLBACK(+[](GtkTextBuffer* buffer, GtkTextIter*, GtkTextMark* mark, gpointer data) {
            if (mark == gtk_text_buffer_get_insert(buffer)) static_cast<Workspace*>(data)->refreshSQLCaret(buffer);
        }), this);
        auto queryScroll = scroller(editor);
        gtk_widget_set_size_request(queryScroll, -1, 100);
        gtk_widget_set_vexpand(queryScroll, false);
        queryTabs.push_back({editor, draft ? draft->title : "Query " + std::to_string(nextTab++), {}});
        auto& document = queryTabs.back();
        document.favorite = draft && draft->favorite;
        if (draft) document.charts = std::move(draft->charts);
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

    GtkWidget* queryWindow(const char* heading, int width, int height) const {
        auto modal = gtk_window_new();
        gtk_window_set_title(GTK_WINDOW(modal), heading);
        gtk_window_set_default_size(GTK_WINDOW(modal), width, height);
        gtk_window_set_transient_for(GTK_WINDOW(modal), GTK_WINDOW(window));
        gtk_window_set_destroy_with_parent(GTK_WINDOW(modal), true);
        gtk_window_set_modal(GTK_WINDOW(modal), true);
        return modal;
    }

    template<class View>
    GtkWidget* openEngineWorkspace(GtkWidget*& workspace, const char* heading, const char* key, int height) {
        if (busy) return nullptr;
        if (workspace) {
            gtk_window_present(GTK_WINDOW(workspace));
            return workspace;
        }
        workspace = queryWindow(heading, 940, height);
        g_object_add_weak_pointer(G_OBJECT(workspace), reinterpret_cast<gpointer*>(&workspace));
        gtk_window_set_hide_on_close(GTK_WINDOW(workspace), true);
        auto view = new View(GTK_WINDOW(workspace), G_APPLICATION(app));
        g_object_set_data_full(G_OBJECT(workspace), key, view, +[](gpointer data) {
            delete static_cast<View*>(data);
        });
        view->show();
        return workspace;
    }

    GtkWidget* openMongoWorkspace() {
        return openEngineWorkspace<MongoView>(mongoWindow, "MongoDB collections", "mongo-workspace", 640);
    }

    GtkWidget* openRedisWorkspace() {
        return openEngineWorkspace<RedisView>(redisWindow, "Redis keys", "redis-workspace", 640);
    }

    GtkWidget* openSqliteWorkspace() {
        return openEngineWorkspace<SqliteView>(sqliteWindow, "SQLite file workspace", "sqlite-workspace", 650);
    }

    GtkWidget* openMySqlWorkspace() {
        return openEngineWorkspace<MySqlView>(mySqlWindow, "MySQL and MariaDB", "mysql-workspace", 650);
    }

    GtkWidget* openCqlWorkspace() {
        return openEngineWorkspace<CqlView>(cqlWindow, "Cassandra and ScyllaDB", "cql-workspace", 650);
    }

    GtkWidget* openArangoWorkspace() {
        return openEngineWorkspace<ArangoView>(arangoWindow, "ArangoDB documents and graphs", "arango-workspace", 650);
    }

    GtkWidget* openCommands() {
        if (busy) return nullptr;
        std::vector<WorkspaceCommand> commands;
        auto add = [&](std::string name, std::string detail, std::function<void()> action, bool enabled = true) {
            if (enabled) commands.push_back({std::move(name), std::move(detail), std::move(action)});
        };
        const auto addressed = *gtk_editable_get_text(GTK_EDITABLE(entry)) != '\0';
        const auto connected = !uri.empty();
        const auto switchable = pending.empty();
        const auto page = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        const auto hasQuery = page >= 0 && !SQLLanguage::trim(editorContents(queryTabs[page].editor)).empty();
        add("Home", "Survey Office", [this] { switchHome(true); });
        add("MongoDB collections", "Read-only workspace", [this] { openMongoWorkspace(); });
        add("Redis keys", "Read-only workspace", [this] { openRedisWorkspace(); });
        add("SQLite file", "Read-only workspace", [this] { openSqliteWorkspace(); });
        add("MySQL and MariaDB", "Read-only SQL workspace", [this] { openMySqlWorkspace(); });
        add("ArangoDB collections", "Documents, edges and named graphs", [this] { openArangoWorkspace(); });
        add("Cassandra and ScyllaDB", "CQL tables, keys and TTL", [this] { openCqlWorkspace(); });
        add("Open workbench", "Tables and queries", [this] { switchHome(false); });
        add("New SQL tab", "Query", [this] { switchHome(false); addTab(); gtk_widget_grab_focus(queryTabs.back().editor); });
        add("New connection", "Connections", [this] { showConnectionEditor(); }, profileStoreReady);
        add("Connection library", "Connections", [this] { showConnections(); }, profileStoreReady);
        add("Connect to PostgreSQL", "Connections", [this] { open(); }, addressed && switchable);
        add("Test connection", "Connections", [this] { testConnection(); }, addressed);
        add(connectedProfile() ? "Edit current profile" : "Save current profile", "Connections",
            [this] { gtk_menu_button_popup(GTK_MENU_BUTTON(profileSave)); }, connected && profileStoreReady);
        add("Disconnect", "Connections", [this] { disconnect(); }, connected && switchable);
        add("Configure SSH", "Connections", [this] { configureSsh(); });
        add("Refresh schema", "Object explorer", [this] { refreshSchema(); }, connected);
        add("Refresh table view", "Tables", [this] { refreshTableView(); }, canRefreshTableView());
        add("Run current statement", "Query", [this] { switchHome(false); query(false); }, connected && hasQuery);
        add("Run all statements", "Query", [this] { switchHome(false); query(false, true); }, connected && hasQuery);
        add("Show SQL results", "Query", [this, page] { switchHome(false); showTab(page); }, page >= 0);
        add("Explain query plan", "Query", [this] { switchHome(false); query(true); }, connected && hasQuery);
        add("Format SQL", "Query", [this] { switchHome(false); formatSQL(); }, hasQuery);
        add("Complete SQL", "Query and completions", [this] { switchHome(false); completeSQL(); }, page >= 0);
        add("Save snippet", "Query", [this] { queryDetails(true); }, hasQuery);
        add("Reopen closed query", "Query", [this] { reopenTab(); }, !library.closed.empty());
        add("Move tab left", "Query", [this] { moveActiveTab(-1); }, page > 0);
        add("Move tab right", "Query", [this] { moveActiveTab(1); },
            page >= 0 && static_cast<size_t>(page + 1) < queryTabs.size());
        add("Query library", "Query and saved snippets", [this] { showQueryLibrary(); });
        add("Query history", "Activity", [this] { showActivity(true); });
        add("Chart results", "Results", [this] { openNewChart(); }, !visibleResultRows.empty());
        add("Saved charts", "Query", [this] { showSavedCharts(); },
            page >= 0 && !queryTabs[page].charts.empty());
        add("Open SQL file", "Query", [this] { openSQLFile(); });
        add("Save SQL file", "Query", [this] { saveSQLFile(); }, page >= 0);
        add("Export CSV", "Results", [this] { exportRows(false); }, !displayed.columns.empty());
        add("Export JSON", "Results", [this] { exportRows(true); }, !displayed.columns.empty());
        add("Copy selected row as JSON", "Results", [this] { copySelectedRow(); }, selectedRow < displayed.rows.size());
        add("Copy selection", "Results and table rows", [this] { copyResultSelection(); },
            !checkedRows.empty() || selectedRow < displayed.rows.size());
        add("Extensions", "PostgreSQL extension inventory", [this] { openExtensions(); });
        for (const auto& item : installedDestinations)
            add(item.title, "In this database", [this, name = item.name] { openInstalledExtension(name); });
        add("Current sessions", "Activity", [this] { showActivity(false); });
        add("Largest tables", "Activity", [this] { showCatalogue("Largest tables", Database::largestTables); }, connected);
        add("Indexes with zero scans", "Activity", [this] {
            showCatalogue("Indexes with zero scans", Database::idleIndexes);
        }, connected);
        add("Query this table in SQL", "Tables", [this] { openTableDraft(); }, selection >= 0);
        add("Resume last table", "Tables", [this] { switchHome(false); resumeLastRelation(); },
            connected && !activeProfile.empty() && lastRelation.has_value());
        add("Relationship diagram", "Tables and foreign keys", [this] { openRelationships(); }, selection >= 0);
        add("Table overview", "Tables", [this] { switchHome(false); inspect(RelationSection::overview); },
            connected && selection >= 0);
        add("Follow foreign key", "Tables and foreign keys", [this] { switchHome(false); openReferences(); },
            connected && resultRelation && selectedRow < displayed.rows.size());
        if (switchable) {
            for (auto index : ConnectionLibrary::ordered(profiles)) {
                const auto& profile = profiles[index];
                auto name = profile.displayName();
                if (std::ranges::count_if(profiles, [&](const auto& candidate) { return candidate.name == profile.name; }) > 1)
                    name += " · " + profile.id.substr(0, 8);
                auto detail = "Saved connection · " + Database::profileEndpoint(profile.address);
                if (!profile.tag.empty()) detail += " · " + profile.tag;
                add("Connect / " + name, detail, [this, id = profile.id] { prepareSavedConnection(id); });
            }
        }
        for (const auto& table : relations)
            add("Browse / " + table.schema + "." + table.name, "Table · " + table.schema,
                [this, table] { switchHome(false); openRelationshipTable(table); });
        for (size_t index = 0; index < queryTabs.size(); ++index) {
            const auto& tab = queryTabs[index];
            if (tab.favorite) add("Favorite / " + tab.title, "Query tab " + std::to_string(index + 1), [this, index] {
                switchHome(false);
                gtk_notebook_set_current_page(GTK_NOTEBOOK(notebook), index);
                gtk_widget_grab_focus(queryTabs[index].editor);
            });
        }
        auto modal = queryWindow("Commands", 590, 430);
        CommandPalette::show(GTK_WINDOW(modal), std::move(commands));
        return modal;
    }

    void openRelationshipTable(const Relation& table, RelationSection page = RelationSection::rows,
                               std::optional<size_t> requestedPage = {}) {
        auto found = std::find_if(relations.begin(), relations.end(), [&](const Relation& item) {
            return item.schema == table.schema && item.name == table.name;
        });
        int index = static_cast<int>(found - relations.begin());
        if (found == relations.end()) {
            const auto group = std::find_if(relations.rbegin(), relations.rend(), [&](const Relation& item) {
                return item.schema == table.schema;
            });
            if (group != relations.rend()) index = static_cast<int>(group.base() - relations.begin());
            relations.insert(relations.begin() + index, table);
            insertExplorerRow(table, index);
        }
        const auto filter = ResultGridOptions::fold(gtk_editable_get_text(GTK_EDITABLE(explorerSearch)));
        if (ResultGridOptions::fold(table.schema + "." + table.name).find(filter) == std::string::npos) {
            gtk_editable_set_text(GTK_EDITABLE(explorerSearch), "");
            gtk_list_box_invalidate_filter(GTK_LIST_BOX(objects));
        }
        restoringRelationSelection = true;
        gtk_list_box_select_row(GTK_LIST_BOX(objects), gtk_list_box_get_row_at_index(GTK_LIST_BOX(objects), index));
        restoringRelationSelection = false;
        inspect(page, requestedPage);
    }

    void resumeWorkspaceOutput() {
        if (busy || uri.empty() || activeProfile.empty()) return;
        if (resumeWorkspaceTool()) return;
        if (lastOutput == WorkspaceOutput::table && lastRelation) {
            resumeLastRelation();
            return;
        }
        const std::string notice = lastOutput == WorkspaceOutput::vectorLab ?
            "Vector Lab is unavailable on this connection. Showing SQL results." : gtk_label_get_text(GTK_LABEL(status));
        const auto tab = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        if (tab >= 0) showTab(tab, false);
        gtk_label_set_text(GTK_LABEL(status), notice.c_str());
    }

    bool resumeWorkspaceTool() {
        if (lastOutput == WorkspaceOutput::activity) {
            showActivity(false);
            return true;
        }
        if (lastOutput == WorkspaceOutput::vectorLab && vectorLabInstalled()) {
            openVectorLab();
            return true;
        }
        return false;
    }

    void resumeLastRelation() {
        if (busy || uri.empty() || activeProfile.empty() || !lastRelation) return;
        const auto bookmark = *lastRelation;
        auto loaded = std::ranges::find_if(relations, [&](const Relation& relation) {
            return relation.schema == bookmark.schema && relation.name == bookmark.name;
        });
        if (loaded != relations.end()) {
            openRelationshipTable(*loaded, bookmark.section, 0);
            return;
        }
        execute(uri, [bookmark](Database& db) {
            try {
                return db.visibleRelation(bookmark);
            } catch (const std::exception& error) {
                throw std::runtime_error(std::string("Could not restore the previous table. ") + error.what());
            }
        }, [this, bookmark](Result result) {
            if (result.rows.empty()) {
                gtk_label_set_text(GTK_LABEL(status), "Previous table unavailable. Choose a relation or run SQL.");
                return;
            }
            const auto& row = result.rows.front();
            openRelationshipTable(Database::catalogueRelation(row), bookmark.section, 0);
        });
    }

    void openRelationships(bool wholeSchema = false) {
        if (busy || selection < 0 || uri.empty()) return;
        const auto focus = relations.at(static_cast<size_t>(selection));
        execute(uri, [focus, wholeSchema](Database& db) { return db.relationshipGraph(focus, wholeSchema); },
            [this, focus, wholeSchema](Result result) {
                showRelationships(focus, wholeSchema, Database::decodeRelationshipGraph(result));
            });
    }

    void openTableDraft() {
        if (busy || selection < 0) return;
        const auto table = relations.at(static_cast<size_t>(selection));
        execute(uri, [table](Database& db) {
            Result result;
            result.rows.push_back({Database::tableDraft(table, db.readableProjection(table))});
            return result;
        }, [this, table](Result result) {
            switchHome(false);
            addTab(SQLDraft{table.name, result.rows.front().front()});
            gtk_label_set_text(GTK_LABEL(status), "Table query opened as a draft.");
        });
    }

    void openReferences(std::optional<size_t> row = {}, std::optional<std::string> column = {}) {
        const auto targetRow = row.value_or(selectedRow);
        if (busy || !resultRelation || targetRow >= displayed.rows.size()) return;
        auto relation = *resultRelation;
        auto values = displayed.rowTextValues(targetRow);
        execute(uri, [relation, values = std::move(values), column](Database& db) { return db.referenceDrafts(relation, values, column); },
            [this, oneColumn = column.has_value()](Result choices) {
                if (choices.rows.empty()) {
                    gtk_label_set_text(GTK_LABEL(status), oneColumn ? "No readable foreign keys use this column." :
                        "No readable outgoing foreign keys on this table.");
                    return;
                }
                const auto indices = std::views::iota(size_t{0}, choices.rows.size());
                if (!choices.truncated && std::ranges::all_of(indices, [&](size_t row) { return choices.isNull(row, 2); })) {
                    gtk_label_set_text(GTK_LABEL(status), "This row has NULL values in its outgoing foreign keys.");
                    return;
                }
                showReferencePicker(choices);
            }, std::nullopt, std::make_shared<SQLCancellation>(SQLCancellation::Kind::read));
    }

    GtkWidget* showReferencePicker(const Result& choices) {
        auto modal = queryWindow("Follow foreign key", 550, 320);
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(body, 16);
        gtk_window_set_child(GTK_WINDOW(modal), body);
        if (choices.truncated) gtk_box_append(GTK_BOX(body), label("Showing the first 100 foreign keys."));
        auto rows = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        for (size_t index = 0; index < choices.rows.size(); ++index) {
            const auto& choice = choices.rows[index];
            auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
            auto description = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
            gtk_box_append(GTK_BOX(description), label(choice[0]));
            auto target = label(choice[1]);
            gtk_widget_add_css_class(target, "dim-label");
            gtk_box_append(GTK_BOX(description), target);
            gtk_widget_set_hexpand(description, true);
            gtk_box_append(GTK_BOX(row), description);
            if (choices.isNull(index, 2)) {
                gtk_box_append(GTK_BOX(row), label("NULL key"));
            } else {
                struct OpenDraft { Workspace* workspace; GtkWindow* window; SQLDraft draft; };
                auto action = new OpenDraft{this, GTK_WINDOW(modal), {"Reference / " + choice[1], choice[2]}};
                auto open = gtk_button_new_with_label("Open SQL draft");
                g_signal_connect_data(open, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
                    const auto action = *static_cast<OpenDraft*>(data);
                    gtk_window_destroy(action.window);
                    action.workspace->addTab(action.draft);
                    gtk_label_set_text(GTK_LABEL(action.workspace->status), "Foreign-key lookup opened as a draft.");
                }), action, +[](gpointer data, GClosure*) { delete static_cast<OpenDraft*>(data); }, G_CONNECT_DEFAULT);
                gtk_box_append(GTK_BOX(row), open);
            }
            gtk_box_append(GTK_BOX(rows), row);
        }
        gtk_box_append(GTK_BOX(body), scroller(rows));
        auto close = gtk_button_new_with_label("Close");
        gtk_widget_set_halign(close, GTK_ALIGN_END);
        g_signal_connect_swapped(close, "clicked", G_CALLBACK(gtk_window_destroy), modal);
        gtk_box_append(GTK_BOX(body), close);
        gtk_window_present(GTK_WINDOW(modal));
        return modal;
    }

    GtkWidget* showRelationships(const Relation& focus, bool wholeSchema, const RelationshipGraph& graph) {
        auto modal = queryWindow("Relationships", 820, 540);
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(body, 16);
        gtk_window_set_child(GTK_WINDOW(modal), body);
        auto toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        auto heading = label(wholeSchema ? focus.schema + " schema" : focus.schema + "." + focus.name);
        gtk_widget_add_css_class(heading, "title-2");
        gtk_widget_set_hexpand(heading, true);
        gtk_box_append(GTK_BOX(toolbar), heading);
        auto scope = gtk_button_new_with_label(wholeSchema ? "Show selected table" : "Show schema");
        struct ScopeAction { Workspace* workspace; GtkWindow* modal; bool schema; };
        auto scopeAction = new ScopeAction{this, GTK_WINDOW(modal), !wholeSchema};
        g_signal_connect_data(scope, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            const auto action = *static_cast<ScopeAction*>(data);
            gtk_window_destroy(action.modal);
            action.workspace->openRelationships(action.schema);
        }), scopeAction, +[](gpointer data, GClosure*) { delete static_cast<ScopeAction*>(data); }, G_CONNECT_DEFAULT);
        gtk_box_append(GTK_BOX(toolbar), scope);
        auto zoom = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.75, 1.4, 0.05);
        gtk_range_set_value(GTK_RANGE(zoom), 1.0);
        gtk_widget_set_size_request(zoom, 110, -1);
        gtk_accessible_update_property(GTK_ACCESSIBLE(zoom), GTK_ACCESSIBLE_PROPERTY_LABEL, "Zoom", -1);
        gtk_box_append(GTK_BOX(toolbar), zoom);
        gtk_box_append(GTK_BOX(body), toolbar);

        auto diagram = new RelationshipDiagram;
        diagram->scale = zoom;
        g_object_set_data(G_OBJECT(modal), "relationship-diagram", diagram);
        diagram->addTable(focus);
        for (const auto& link : graph.links)
            diagram->edges.push_back({diagram->addTable(link.source), diagram->addTable(link.target)});
        auto overlay = gtk_overlay_new();
        diagram->canvas = gtk_drawing_area_new();
        gtk_overlay_set_child(GTK_OVERLAY(overlay), diagram->canvas);
        gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(diagram->canvas),
            +[](GtkDrawingArea* area, cairo_t* cr, int, int, gpointer data) {
                static_cast<RelationshipDiagram*>(data)->draw(GTK_WIDGET(area), cr);
            }, diagram, +[](gpointer data) { delete static_cast<RelationshipDiagram*>(data); });
        diagram->fixed = gtk_fixed_new();
        gtk_overlay_add_overlay(GTK_OVERLAY(overlay), diagram->fixed);
        gtk_accessible_update_property(GTK_ACCESSIBLE(overlay), GTK_ACCESSIBLE_PROPERTY_LABEL, "Foreign key map", -1);
        struct OpenAction { Workspace* workspace; GtkWindow* modal; Relation table; };
        for (const auto& table : diagram->tables) {
            auto card = gtk_button_new();
            auto name = label(table.schema + "." + table.name);
            gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
            gtk_label_set_max_width_chars(GTK_LABEL(name), 14);
            gtk_button_set_child(GTK_BUTTON(card), name);
            const auto hint = "Browse rows in " + table.schema + "." + table.name;
            gtk_widget_set_tooltip_text(card, hint.c_str());
            gtk_accessible_update_property(GTK_ACCESSIBLE(card), GTK_ACCESSIBLE_PROPERTY_LABEL, hint.c_str(), -1);
            if (diagram->cards.empty()) gtk_widget_add_css_class(card, "suggested-action");
            auto action = new OpenAction{this, GTK_WINDOW(modal), table};
            g_signal_connect_data(card, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
                const auto action = *static_cast<OpenAction*>(data);
                gtk_window_destroy(action.modal);
                action.workspace->openRelationshipTable(action.table);
            }), action, +[](gpointer data, GClosure*) { delete static_cast<OpenAction*>(data); }, G_CONNECT_DEFAULT);
            diagram->cards.push_back(card);
            gtk_fixed_put(GTK_FIXED(diagram->fixed), card, 0, 0);
        }
        diagram->resize(1.0);
        g_signal_connect(zoom, "value-changed", G_CALLBACK(+[](GtkRange* range, gpointer data) {
            static_cast<RelationshipDiagram*>(data)->resize(gtk_range_get_value(range));
        }), diagram);
        gtk_box_append(GTK_BOX(body), scroller(overlay));

        const auto notice = graph.truncated ? "Showing the first 40 foreign keys." : graph.links.empty()
            ? "No visible declared foreign keys in this scope."
            : "Arrows point to referenced tables. Select a table to browse its rows.";
        gtk_box_append(GTK_BOX(body), label(notice));
        if (!graph.links.empty()) {
            auto keys = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
            for (const auto& link : graph.links) {
                auto description = label(link.name + "  ·  " + link.source.schema + "." + link.source.name + " (" +
                    link.sourceColumns + ") → " + link.target.schema + "." + link.target.name + " (" + link.targetColumns + ")");
                gtk_label_set_wrap(GTK_LABEL(description), true);
                gtk_label_set_selectable(GTK_LABEL(description), true);
                gtk_box_append(GTK_BOX(keys), description);
            }
            auto keyScroll = scroller(keys);
            gtk_widget_set_size_request(keyScroll, -1, 128);
            gtk_widget_set_vexpand(keyScroll, false);
            gtk_box_append(GTK_BOX(body), keyScroll);
        }
        gtk_window_present(GTK_WINDOW(modal));
        return modal;
    }

    void queryDetails(bool snippet) {
        auto page = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        if (busy || page < 0) return;
        auto& tab = queryTabs[page];
        std::string sql;
        if (snippet) {
            auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(tab.editor));
            GtkTextIter start, end;
            if (gtk_text_buffer_get_selection_bounds(buffer, &start, &end)) {
                std::unique_ptr<char, decltype(&g_free)> selected(
                    gtk_text_buffer_get_text(buffer, &start, &end, false), g_free);
                sql = selected.get();
            }
            if (SQLLanguage::trim(sql).empty()) sql = editorContents(tab.editor);
            if (SQLLanguage::trim(sql).empty()) {
                gtk_label_set_text(GTK_LABEL(status), "Enter some SQL before saving a snippet.");
                return;
            }
        }
        auto modal = queryWindow(snippet ? "Save to query library" : "Query details", 470, 165);
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(body, 14);
        gtk_window_set_child(GTK_WINDOW(modal), body);
        gtk_box_append(GTK_BOX(body), label(snippet ? "Snippet name" : "Query name"));
        auto name = gtk_entry_new();
        gtk_editable_set_text(GTK_EDITABLE(name), tab.title.c_str());
        gtk_box_append(GTK_BOX(body), name);
        GtkWidget* favorite = nullptr;
        if (!snippet) {
            favorite = gtk_check_button_new_with_label("Favorite this query");
            gtk_check_button_set_active(GTK_CHECK_BUTTON(favorite), tab.favorite);
            gtk_box_append(GTK_BOX(body), favorite);
        }
        auto actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_halign(actions, GTK_ALIGN_END);
        auto cancel = gtk_button_new_with_label("Cancel");
        auto save = gtk_button_new_with_label("Save");
        gtk_widget_add_css_class(save, "suggested-action");
        gtk_box_append(GTK_BOX(actions), cancel);
        gtk_box_append(GTK_BOX(actions), save);
        gtk_box_append(GTK_BOX(body), actions);
        g_signal_connect_swapped(cancel, "clicked", G_CALLBACK(gtk_window_destroy), modal);
        struct Form {
            Workspace* owner;
            GtkWidget *modal, *name, *favorite;
            int page;
            std::string sql;
        };
        auto form = new Form{this, modal, name, favorite, page, std::move(sql)};
        g_signal_connect_data(save, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto form = static_cast<Form*>(data);
            auto name = SQLLanguage::trim(gtk_editable_get_text(GTK_EDITABLE(form->name)));
            if (name.empty()) return;
            auto self = form->owner;
            if (form->favorite) {
                auto& tab = self->queryTabs[form->page];
                tab.title = name;
                tab.favorite = gtk_check_button_get_active(GTK_CHECK_BUTTON(form->favorite));
                auto notebook = GTK_NOTEBOOK(self->notebook);
                auto tabLabel = gtk_notebook_get_tab_label(notebook, gtk_notebook_get_nth_page(notebook, form->page));
                gtk_label_set_text(GTK_LABEL(tabLabel), tabCaption(tab).c_str());
                self->flushDrafts();
            } else {
                self->library.snippets.push_back({name, form->sql});
                if (self->persistLibrary()) gtk_label_set_text(GTK_LABEL(self->status), "Snippet saved locally.");
            }
            gtk_window_destroy(GTK_WINDOW(form->modal));
        }), form, +[](gpointer data, GClosure*) { delete static_cast<Form*>(data); }, G_CONNECT_DEFAULT);
        gtk_window_set_default_widget(GTK_WINDOW(modal), save);
        gtk_entry_set_activates_default(GTK_ENTRY(name), true);
        gtk_window_present(GTK_WINDOW(modal));
    }

    void showQueryLibrary() {
        auto modal = queryWindow("Query library", 650, 410);
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(body, 14);
        gtk_window_set_child(GTK_WINDOW(modal), body);
        auto list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        if (library.snippets.empty()) gtk_box_append(GTK_BOX(list), label("No snippets yet. Save SQL from Query tools."));
        for (size_t index = 0; index < library.snippets.size(); ++index) {
            const auto& snippet = library.snippets[index];
            auto card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
            gtk_box_append(GTK_BOX(card), label(snippet.title));
            auto preview = label(snippet.sql);
            gtk_label_set_wrap(GTK_LABEL(preview), true);
            gtk_label_set_lines(GTK_LABEL(preview), 3);
            gtk_label_set_ellipsize(GTK_LABEL(preview), PANGO_ELLIPSIZE_END);
            gtk_box_append(GTK_BOX(card), preview);
            auto choices = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
            auto open = gtk_button_new_with_label("Open in new tab");
            auto remove = gtk_button_new_with_label("Delete…");
            gtk_box_append(GTK_BOX(choices), open);
            gtk_box_append(GTK_BOX(choices), remove);
            gtk_box_append(GTK_BOX(card), choices);
            gtk_box_append(GTK_BOX(list), card);
            for (auto button : {open, remove}) {
                g_object_set_data(G_OBJECT(button), "index", GSIZE_TO_POINTER(index));
                g_object_set_data(G_OBJECT(button), "modal", modal);
            }
            g_signal_connect(open, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                auto self = static_cast<Workspace*>(data);
                auto index = GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(button), "index"));
                gtk_window_destroy(GTK_WINDOW(g_object_get_data(G_OBJECT(button), "modal")));
                self->switchHome(false);
                self->addTab(self->library.snippets.at(index));
                gtk_widget_grab_focus(self->queryTabs.back().editor);
            }), this);
            g_signal_connect(remove, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                auto self = static_cast<Workspace*>(data);
                auto index = GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(button), "index"));
                auto modal = GTK_WINDOW(g_object_get_data(G_OBJECT(button), "modal"));
                self->confirmSnippetDeletion(index, modal);
            }), this);
        }
        gtk_box_append(GTK_BOX(body), scroller(list));
        auto close = gtk_button_new_with_label("Close");
        gtk_widget_set_halign(close, GTK_ALIGN_END);
        gtk_box_append(GTK_BOX(body), close);
        g_signal_connect_swapped(close, "clicked", G_CALLBACK(gtk_window_destroy), modal);
        gtk_window_present(GTK_WINDOW(modal));
    }

    void confirmSnippetDeletion(size_t index, GtkWindow* modal) {
        auto alert = gtk_alert_dialog_new("%s", "Delete saved snippet?");
        gtk_alert_dialog_set_detail(alert, library.snippets.at(index).title.c_str());
        const char* buttons[] = {"Cancel", "Delete", nullptr};
        gtk_alert_dialog_set_buttons(alert, buttons);
        gtk_alert_dialog_set_cancel_button(alert, 0);
        gtk_alert_dialog_set_default_button(alert, 0);
        struct Deletion {
            Workspace* owner;
            GtkWindow* modal;
            size_t index;
        };
        auto deletion = new Deletion{this, GTK_WINDOW(g_object_ref(modal)), index};
        gtk_alert_dialog_choose(alert, modal, nullptr, +[](GObject* source, GAsyncResult* result, gpointer data) {
            std::unique_ptr<Deletion> deletion(static_cast<Deletion*>(data));
            if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, nullptr) == 1) {
                auto self = deletion->owner;
                self->library.snippets.erase(self->library.snippets.begin() + deletion->index);
                self->persistLibrary();
                gtk_window_destroy(deletion->modal);
                self->showQueryLibrary();
            }
            g_object_unref(deletion->modal);
        }, deletion);
        g_object_unref(alert);
    }

    void loadProfiles() {
        profileStoreReady = false;
        try {
            profiles = store.profiles();
            for (const auto& p : profiles)
                gtk_string_list_append(profileNames(), p.displayName().c_str());
            profileStoreReady = true;
        } catch (const std::exception& error) {
            gtk_label_set_text(GTK_LABEL(status), error.what());
        }
    }

    const SavedConnection* connectedProfile() const {
        auto found = std::find_if(profiles.begin(), profiles.end(), [this](const auto& profile) { return profile.id == activeProfile; });
        return uri.empty() || found == profiles.end() ? nullptr : &*found;
    }

    void pickProfile() {
        if (syncingProfileNames) return;
        auto profile = selectedConnection();
        gtk_editable_set_text(GTK_EDITABLE(entry), profile ? profile->address.c_str() : "");
        gtk_editable_set_text(GTK_EDITABLE(passwordEntry), "");
        configuredSsh = profile ? profile->ssh : std::nullopt;
        const bool reusable = profile && (profile->rememberPassword ||
            !sessionProfilePasswords.password(profile, profile->address, configuredSsh).empty());
        gtk_entry_set_placeholder_text(GTK_ENTRY(passwordEntry), reusable ? "Override saved password" : "Password (optional)");
        enteredSshSecret.clear();
        gtk_button_set_label(GTK_BUTTON(sshButton), configuredSsh ? "SSH on…" : "SSH…");
    }

    void prepareSavedConnection(const std::string& id, bool reconnect = false) {
        if (busy) return;
        auto profile = std::ranges::find(profiles, id, &SavedConnection::id);
        if (profile == profiles.end()) return;
        if (!reconnect && activeProfileSettings && activeProfileSettings->matchesSessionSettings(*profile)) {
            switchHome(false);
            gtk_label_set_text(GTK_LABEL(status), ("Using active session · " + profile->name).c_str());
            resumeWorkspaceTool();
            return;
        }
        if (!pending.empty()) return;
        gtk_drop_down_set_selected(GTK_DROP_DOWN(profilePicker), profile - profiles.begin() + 1);
        pickProfile();
        if (!retryPassword.contains(profile->id) &&
            (profile->rememberPassword || !sessionProfilePasswords.password(&*profile, profile->address, profile->ssh).empty())) open();
        else gtk_widget_grab_focus(passwordEntry);
    }

    void rememberConnected(const std::string& id) {
        if (!profileStoreReady) return;
        auto updated = profiles;
        auto entry = std::ranges::find(updated, id, &SavedConnection::id);
        if (entry == updated.end()) return;
        entry->lastConnected = g_get_real_time();
        try {
            store.saveProfiles(updated);
            profiles = std::move(updated);
        } catch (const std::exception&) {
            gtk_label_set_text(GTK_LABEL(status), "Connected. Could not save the last connected time.");
        }
    }

    void replaceProfileLabel(size_t index) {
        const auto previous = gtk_drop_down_get_selected(GTK_DROP_DOWN(profilePicker));
        const auto title = profiles[index].displayName();
        const char* replacement[] = {title.c_str(), nullptr};
        syncingProfileNames = true;
        gtk_string_list_splice(profileNames(), index + 1, 1, replacement);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(profilePicker), previous);
        syncingProfileNames = false;
    }

    GtkWidget* showConnections() {
        if (busy || !profileStoreReady) return nullptr;
        auto modal = queryWindow("Connections", 745, 420);
        ConnectionLibrary::Actions actions;
        actions.connect = [this](std::string id, bool reconnect) { prepareSavedConnection(id, reconnect); };
        actions.disconnect = [this] { disconnect(); };
        actions.remove = [this](std::string id) { confirmRemoveProfile(std::move(id)); };
        actions.create = [this] { showConnectionEditor(); };
        actions.edit = [this](std::string id) { showConnectionEditor(std::move(id)); };
        actions.save = [this](SavedConnection edited) {
            auto updated = profiles;
            auto current = std::ranges::find(updated, edited.id, &SavedConnection::id);
            if (current == updated.end()) throw std::runtime_error("The saved connection is unavailable.");
            auto index = static_cast<size_t>(current - updated.begin());
            current->name = std::move(edited.name);
            current->tag = std::move(edited.tag);
            current->favorite = edited.favorite;
            current->production = edited.production;
            store.saveProfiles(updated);
            profiles = std::move(updated);
            replaceProfileLabel(index);
            if (!uri.empty() && activeProfile == profiles[index].id) activeProduction = edited.production;
            updateControls();
            return profiles;
        };
        actions.duplicate = [this](std::string id) {
            auto profile = std::ranges::find(profiles, id, &SavedConnection::id);
            if (profile == profiles.end()) throw std::runtime_error("The saved connection is unavailable.");
            auto copy = ConnectionLibrary::duplicate(*profile);
            auto updated = profiles;
            updated.push_back(copy);
            store.saveProfiles(updated);
            profiles = std::move(updated);
            gtk_string_list_append(profileNames(), copy.displayName().c_str());
            return std::make_pair(profiles, copy.id);
        };
        auto view = new ConnectionLibrary::View(GTK_WINDOW(modal), profiles,
            connectedProfile() ? activeProfile : "", activeProfileSettings, connectionFailures, pending.empty(), std::move(actions));
        g_object_set_data_full(G_OBJECT(modal), "connection-library", view, +[](gpointer data) {
            delete static_cast<ConnectionLibrary::View*>(data);
        });
        view->show();
        return modal;
    }

    GtkWidget* showConnectionEditor(std::string id = {}) {
        if (busy || !profileStoreReady) return nullptr;
        std::optional<SavedConnection> original;
        if (!id.empty()) {
            auto profile = std::ranges::find(profiles, id, &SavedConnection::id);
            if (profile == profiles.end()) return nullptr;
            original = *profile;
        }
        std::string priorAddress;
        try {
            if (original) priorAddress = Database::savedAddress(original->address);
        } catch (const std::exception& error) {
            gtk_label_set_text(GTK_LABEL(status), error.what());
            return nullptr;
        }
        auto modal = queryWindow(original ? "Edit PostgreSQL connection" : "New PostgreSQL connection", 590, 520);
        const auto sessionCredential = original ? sessionProfilePasswords.password(&*original, original->address, original->ssh) : "";
        ConnectionEditor::Actions actions;
        actions.test = [original, priorAddress, sessionCredential](SavedConnection& candidate,
                                                const std::string& password, const std::string& sshSecret, GCancellable* cancel) {
            auto cancelled = [cancel] { return g_cancellable_is_cancelled(cancel); };
            const auto sameRoute = original && candidate.usesRouteOf(*original);
            const auto reusable = candidate.address == priorAddress && sameRoute && original->rememberPassword && candidate.rememberPassword;
            const auto& entered = password.empty() && candidate.address == priorAddress && sameRoute &&
                candidate.passwordPolicy() == ProfilePasswordPolicy::session ? sessionCredential : password;
            const auto credential = checkedProfileCredential(candidate.address, entered, reusable ? original->passwordKey() : "");
            const auto sshId = original ? rememberedSshProfile(&*original, original->id, candidate.ssh) : "";
            if (cancelled()) throw std::runtime_error("Connection test cancelled.");
            auto transport = checkedConnectTransport(candidate.address, candidate.ssh, sshSecret, sshId);
            auto report = Database::probeConnection(transport.address, credential, cancelled);
            candidate.ssh = std::move(transport.settings);
            return report + (transport.tunnel ? " · SSH" : "");
        };
        actions.save = [workspace = store, saved = profiles, original, priorAddress](SavedConnection& profile,
                                                                                    const std::string& entered,
                                                                                    const std::string& sshSecret) {
            const auto remember = profile.rememberPassword;
            const auto previouslyRemembered = original && original->rememberPassword;
            const auto sameRoute = original && profile.usesRouteOf(*original);
            if (remember && entered.empty() && (profile.address != priorAddress || !sameRoute || !previouslyRemembered))
                throw std::runtime_error("Enter a password or clear Remember password for this connection.");
            const auto hasNewSecret = remember && !entered.empty();
            if (hasNewSecret) {
                std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free);
                profile.passwordId = id.get();
            } else if (!remember) {
                profile.passwordId.clear();
            }
            const bool rememberSsh = profile.ssh && profile.ssh->rememberSecret;
            const bool previouslyRememberedSsh = original && original->ssh && original->ssh->rememberSecret;
            if (rememberSsh && sshSecret.empty() && !(previouslyRememberedSsh && sameRoute))
                throw std::runtime_error("Enter the SSH password or passphrase or clear Remember SSH secret.");
            const bool hasNewSshSecret = rememberSsh && !sshSecret.empty();
            if (hasNewSshSecret) {
                std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free);
                profile.sshSecretId = id.get();
            } else if (!rememberSsh) {
                profile.sshSecretId.clear();
            }
            auto updated = saved;
            auto index = std::ranges::find(updated, profile.id, &SavedConnection::id);
            if (index == updated.end()) updated.push_back(profile);
            else *index = profile;
            std::vector<std::pair<std::string, std::string>> additions;
            if (hasNewSecret) additions.emplace_back(profile.passwordKey(), entered);
            if (hasNewSshSecret) additions.emplace_back(profile.sshSecretKey(), sshSecret);
            const auto removed = ProfilePasswords::saveProfiles(workspace, updated, additions,
                original ? original->credentialKeys() : std::vector<std::string>{});
            return removed ? std::string{} : std::string(" An old credential could not be removed from the desktop keyring.");
        };
        auto opening = std::make_shared<std::optional<PreparedConnection>>();
        if (pending.empty()) {
            actions.open = [persist = actions.save, original, priorAddress, opening, sessionCredential](SavedConnection& candidate,
                    const std::string& password, const std::string& sshSecret) {
                const auto sameRoute = original && candidate.usesRouteOf(*original);
                const auto reusable = candidate.address == priorAddress && sameRoute &&
                    original->rememberPassword && candidate.rememberPassword;
                const auto& entered = password.empty() && candidate.address == priorAddress && sameRoute &&
                    candidate.passwordPolicy() == ProfilePasswordPolicy::session ? sessionCredential : password;
                const auto sshId = original ? rememberedSshProfile(&*original, original->id, candidate.ssh) : "";
                auto prepared = prepareConnection(candidate.address, entered, reusable ? original->passwordKey() : "",
                    candidate.ssh, sshSecret, sshId);
                candidate.ssh = prepared.transport.settings;
                candidate.lastConnected = g_get_real_time();
                auto notice = persist(candidate, password, sshSecret);
                opening->emplace(std::move(prepared));
                return notice;
            };
        }
        actions.accepted = [this, original, priorAddress, opening](SavedConnection updated, std::string notice, bool enteredPassword) {
            if (closing) return;
            connectionFailures.erase(updated.id);
            retryPassword.erase(updated.id);
            const auto sameAddress = priorAddress == updated.address && original && original->ssh == updated.ssh;
            if (updated.passwordPolicy() != ProfilePasswordPolicy::session || priorAddress != updated.address ||
                !original || !updated.usesRouteOf(*original) || enteredPassword)
                sessionProfilePasswords.remove(updated.id);
            auto existing = std::ranges::find(profiles, updated.id, &SavedConnection::id);
            const auto position = existing - profiles.begin();
            if (existing == profiles.end()) {
                profiles.push_back(updated);
                gtk_string_list_append(profileNames(), updated.displayName().c_str());
            } else {
                *existing = updated;
                replaceProfileLabel(position);
                if (gtk_drop_down_get_selected(GTK_DROP_DOWN(profilePicker)) == position + 1 && original &&
                    g_strcmp0(gtk_editable_get_text(GTK_EDITABLE(entry)), original->address.c_str()) == 0) pickProfile();
            }
            if (*opening) {
                gtk_drop_down_set_selected(GTK_DROP_DOWN(profilePicker), static_cast<guint>(position + 1));
                pickProfile();
                finishConnecting(updated.address, &updated, std::move(**opening), false);
                if (!notice.empty()) {
                    auto message = std::string(gtk_label_get_text(GTK_LABEL(status))) + notice;
                    gtk_label_set_text(GTK_LABEL(status), message.c_str());
                }
                updateControls();
                return;
            }
            if (!uri.empty() && updated.id == activeProfile && sameAddress) activeProduction = updated.production;
            const auto message = !sameAddress && !uri.empty() && updated.id == activeProfile ?
                "Profile saved. The active session still uses its earlier endpoint." : "Saved " + updated.name + ".";
            gtk_label_set_text(GTK_LABEL(status), (message + notice).c_str());
            updateControls();
        };
        auto view = new ConnectionEditor::View(GTK_WINDOW(modal), G_APPLICATION(app), original, std::move(actions));
        g_object_set_data_full(G_OBJECT(modal), "connection-editor", view, +[](gpointer data) {
            delete static_cast<ConnectionEditor::View*>(data);
        });
        try {
            view->show();
        } catch (const std::exception& error) {
            gtk_window_destroy(GTK_WINDOW(modal));
            gtk_label_set_text(GTK_LABEL(status), error.what());
            return nullptr;
        }
        return modal;
    }

    void configureSsh() {
        if (busy) return;
        auto modal = queryWindow("PostgreSQL SSH tunnel", 540, 410);
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(body, 14);
        gtk_window_set_child(GTK_WINDOW(modal), body);
        gtk_box_append(GTK_BOX(body), label("Connect to PostgreSQL through a bastion. SSH listens on loopback only."));
        struct Form {
            Workspace* owner;
            GtkWidget *modal, *host, *port, *user, *key, *secret, *remember, *trust, *notice;
            std::optional<SshSettings> prior;
        };
        auto fields = gtk_grid_new();
        gtk_grid_set_column_spacing(GTK_GRID(fields), 12);
        gtk_grid_set_row_spacing(GTK_GRID(fields), 8);
        auto field = [fields](int row, const char* title, const std::string& value, bool secret = false) {
            auto entry = gtk_entry_new();
            gtk_entry_set_visibility(GTK_ENTRY(entry), !secret);
            gtk_editable_set_text(GTK_EDITABLE(entry), value.c_str());
            gtk_widget_set_hexpand(entry, true);
            gtk_accessible_update_property(GTK_ACCESSIBLE(entry), GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
            gtk_grid_attach(GTK_GRID(fields), label(title), 0, row, 1, 1);
            gtk_grid_attach(GTK_GRID(fields), entry, 1, row, 1, 1);
            return entry;
        };
        const auto settings = configuredSsh.value_or(SshSettings{});
        auto host = field(0, "SSH host", settings.host);
        auto port = field(1, "SSH port", std::to_string(settings.port));
        auto user = field(2, "SSH user", settings.user);
        auto key = field(3, "Private key path (optional)", settings.keyFile);
        auto chooseKey = gtk_button_new_with_label("Choose key…");
        gtk_grid_attach(GTK_GRID(fields), chooseKey, 2, 3, 1, 1);
        g_signal_connect_swapped(chooseKey, "clicked", G_CALLBACK(+[](GtkWidget* key) {
            auto chooser = gtk_file_dialog_new();
            gtk_file_dialog_set_title(chooser, "Choose SSH private key");
            gtk_file_dialog_open(chooser, GTK_WINDOW(gtk_widget_get_root(key)), nullptr,
                +[](GObject* source, GAsyncResult* result, gpointer data) {
                    auto key = GTK_EDITABLE(data);
                    auto file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, nullptr);
                    if (file) {
                        auto path = g_file_get_path(file);
                        if (path) gtk_editable_set_text(key, path);
                        g_free(path);
                        g_object_unref(file);
                    }
                    g_object_unref(key);
                }, g_object_ref(key));
            g_object_unref(chooser);
        }), key);
        auto secret = field(4, "SSH password or key passphrase", enteredSshSecret, true);
        gtk_box_append(GTK_BOX(body), fields);
        auto remember = gtk_check_button_new_with_label("Remember SSH secret when saving the profile");
        gtk_check_button_set_active(GTK_CHECK_BUTTON(remember), settings.rememberSecret);
        gtk_box_append(GTK_BOX(body), remember);
        auto trust = gtk_check_button_new_with_label("Reset recorded SSH host key on reconnect");
        gtk_widget_set_sensitive(trust, !settings.hostKey.empty());
        gtk_box_append(GTK_BOX(body), trust);
        auto notice = label(settings.hostKey.empty() ? "The first successful connection records the server key." : "This endpoint has a recorded host key.");
        gtk_label_set_wrap(GTK_LABEL(notice), true);
        gtk_box_append(GTK_BOX(body), notice);
        auto actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        auto direct = gtk_button_new_with_label("Use direct connection");
        auto cancel = gtk_button_new_with_label("Cancel");
        auto apply = gtk_button_new_with_label("Use SSH tunnel");
        for (auto action : {direct, cancel, apply}) gtk_box_append(GTK_BOX(actions), action);
        gtk_box_append(GTK_BOX(body), actions);
        auto form = new Form{this, modal, host, port, user, key, secret, remember, trust, notice, configuredSsh};
        g_object_set_data_full(G_OBJECT(modal), "ssh-form", form, +[](gpointer data) { delete static_cast<Form*>(data); });
        auto clearSecret = +[](GtkWidget* input) {
            if (!*gtk_editable_get_text(GTK_EDITABLE(input))) return;
            gtk_entry_set_placeholder_text(GTK_ENTRY(input), "Re-enter for this SSH route");
            gtk_editable_set_text(GTK_EDITABLE(input), "");
        };
        for (auto input : {host, port, user, key})
            g_signal_connect_swapped(input, "changed", G_CALLBACK(clearSecret), secret);
        g_signal_connect(trust, "toggled", G_CALLBACK(+[](GtkCheckButton* trust, gpointer data) {
            auto input = GTK_ENTRY(data);
            if (gtk_check_button_get_active(trust) && *gtk_editable_get_text(GTK_EDITABLE(input))) {
                gtk_entry_set_placeholder_text(input, "Re-enter for this SSH route");
                gtk_editable_set_text(GTK_EDITABLE(input), "");
            }
        }), secret);
        g_signal_connect_swapped(cancel, "clicked", G_CALLBACK(gtk_window_destroy), modal);
        g_signal_connect_swapped(direct, "clicked", G_CALLBACK(+[](Form* form) {
            if (form->prior) gtk_editable_set_text(GTK_EDITABLE(form->owner->passwordEntry), "");
            form->owner->configuredSsh.reset();
            form->owner->enteredSshSecret.clear();
            form->owner->updateControls();
            gtk_window_destroy(GTK_WINDOW(form->modal));
        }), form);
        g_signal_connect_swapped(apply, "clicked", G_CALLBACK(+[](Form* form) {
            auto text = [](GtkWidget* field) { return std::string(gtk_editable_get_text(GTK_EDITABLE(field))); };
            const auto port = text(form->port);
            const int value = !port.empty() && port.size() <= 5 && port.find_first_not_of("0123456789") == std::string::npos ? std::stoi(port) : 0;
            SshSettings settings;
            settings.host = text(form->host);
            settings.user = text(form->user);
            settings.port = value;
            settings.keyFile = text(form->key);
            settings.rememberSecret = gtk_check_button_get_active(GTK_CHECK_BUTTON(form->remember));
            if (settings.host.empty() || settings.user.empty() || value < 1 || value > 65535) {
                gtk_label_set_text(GTK_LABEL(form->notice), "Enter an SSH host, user, and port from 1 to 65535.");
                return;
            }
            if (form->prior && form->prior->host == settings.host && form->prior->port == value &&
                !gtk_check_button_get_active(GTK_CHECK_BUTTON(form->trust))) settings.hostKey = form->prior->hostKey;
            if (!form->prior || !settings.matchesAuthentication(*form->prior))
                gtk_editable_set_text(GTK_EDITABLE(form->owner->passwordEntry), "");
            form->owner->configuredSsh = std::move(settings);
            form->owner->enteredSshSecret = text(form->secret);
            form->owner->updateControls();
            gtk_window_destroy(GTK_WINDOW(form->modal));
        }), form);
        gtk_window_present(GTK_WINDOW(modal));
    }

    void saveProfile() {
        if (busy || uri.empty() || !profileStoreReady) return;
        std::unique_ptr<char, decltype(&g_free)> text(g_strdup(gtk_editable_get_text(GTK_EDITABLE(profileName))), g_free);
        if (!*g_strstrip(text.get())) {
            gtk_label_set_text(GTK_LABEL(profileNotice), "Enter a profile name.");
            return;
        }
        try {
            if (const auto existing = connectedProfile(); existing &&
                (Database::savedAddress(sourceUri) != Database::savedAddress(existing->address) ||
                 (existing->ssh ? (!connectedSsh || !connectedSsh->matchesAuthentication(*existing->ssh)) : connectedSsh.has_value())))
                throw std::runtime_error("Reconnect with the saved endpoint to update its credential.");
            bool production = gtk_check_button_get_active(GTK_CHECK_BUTTON(profileProduction));
            const auto policy = static_cast<ProfilePasswordPolicy>(gtk_drop_down_get_selected(GTK_DROP_DOWN(profilePasswordPolicy)));
            const bool remember = policy == ProfilePasswordPolicy::keyring;
            const bool rememberSsh = connectedSsh && connectedSsh->rememberSecret && !sessionSshSecret.empty();
            if (remember && password.empty()) throw std::runtime_error("Connect with a PostgreSQL password before saving it to the desktop keyring.");
            auto updated = profiles;
            auto entry = std::find_if(updated.begin(), updated.end(), [this](const auto& p) { return p.id == activeProfile; });
            auto index = static_cast<guint>(std::distance(updated.begin(), entry));
            bool isNew = entry == updated.end();
            const auto previousCredentials = isNew ? std::vector<std::string>{} : entry->credentialKeys();
            if (isNew) {
                std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free);
                updated.push_back({id.get(), text.get(), Database::savedAddress(sourceUri), production, remember});
                updated.back().lastConnected = g_get_real_time();
            } else {
                entry->name = text.get();
                entry->production = production;
            }
            updated[index].setPasswordPolicy(policy);
            updated[index].passwordId.clear();
            if (remember && !isNew) {
                std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free);
                updated[index].passwordId = id.get();
            }
            updated[index].ssh = connectedSsh;
            if (updated[index].ssh) updated[index].ssh->rememberSecret = rememberSsh;
            updated[index].sshSecretId.clear();
            if (rememberSsh && !isNew) {
                std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free);
                updated[index].sshSecretId = id.get();
            }
            auto saved = std::make_shared<std::vector<SavedConnection>>(std::move(updated));
            perform({}, [saved, index, remember, rememberSsh, previousCredentials,
                         sshSecret = sessionSshSecret, workspace = store](const auto&, const auto& credential) {
                Result outcome;
                const auto& profile = saved->at(index);
                try {
                    std::vector<std::pair<std::string, std::string>> additions;
                    if (remember) additions.emplace_back(profile.passwordKey(), credential);
                    if (rememberSsh) additions.emplace_back(profile.sshSecretKey(), sshSecret);
                    if (!ProfilePasswords::saveProfiles(workspace, *saved, additions, previousCredentials))
                        outcome.connectionLabel = " An old credential could not be removed from the desktop keyring.";
                } catch (const std::exception& error) {
                    outcome.rows = {{error.what()}};
                }
                return outcome;
            }, [this, saved, index, isNew](Result outcome) {
                if (!outcome.rows.empty()) {
                    gtk_label_set_text(GTK_LABEL(profileNotice), outcome.rows.front().front().c_str());
                    gtk_label_set_text(GTK_LABEL(status), outcome.rows.front().front().c_str());
                    return;
                }
                const bool settingsWereCurrent = isNew || (activeProfileSettings && activeProfileSettings->matchesSessionSettings(profiles[index]));
                profiles = std::move(*saved);
                const auto& profile = profiles[index];
                if (settingsWereCurrent) activeProfileSettings = profile;
                if (settingsWereCurrent) { connectionFailures.erase(profile.id); retryPassword.erase(profile.id); }
                sessionProfilePasswords.remember(password, profile, profile.address, connectedSsh);
                const auto displayName = profile.displayName();
                activeProfile = profile.id;
                activeProduction = profile.production;
                if (isNew) {
                    workspaceWritable = true;
                    gtk_string_list_append(profileNames(), displayName.c_str());
                } else {
                    const char* replacement[] = {displayName.c_str(), nullptr};
                    gtk_string_list_splice(profileNames(), index + 1, 1, replacement);
                }
                gtk_drop_down_set_selected(GTK_DROP_DOWN(profilePicker), index + 1);
                pickProfile();
                gtk_menu_button_popdown(GTK_MENU_BUTTON(profileSave));
                gtk_label_set_text(GTK_LABEL(status), ("Saved " + profile.name + "." + outcome.connectionLabel).c_str());
                flushDrafts();
            }, password, "Saving PostgreSQL profile…");
        } catch (const std::exception& error) {
            gtk_label_set_text(GTK_LABEL(profileNotice), error.what());
        }
    }

    void confirmRemoveProfile(std::string id = {}) {
        auto found = std::ranges::find(profiles, id, &SavedConnection::id);
        const auto target = id.empty() ? selectedConnection() : found == profiles.end() ? nullptr : &*found;
        if (!target || busy || !profileStoreReady) return;
        auto alert = gtk_alert_dialog_new("Remove saved profile?");
        auto details = target->name + " and its remembered password will be removed from the connection list. Saved SQL and the current session are kept.";
        gtk_alert_dialog_set_detail(alert, details.c_str());
        const char* buttons[] = {"Cancel", "Remove profile", nullptr};
        gtk_alert_dialog_set_buttons(alert, buttons);
        gtk_alert_dialog_set_cancel_button(alert, 0);
        gtk_alert_dialog_set_default_button(alert, 0);
        struct Removal { Workspace* owner; std::string id; };
        auto removal = new Removal{this, target->id};
        gtk_menu_button_popdown(GTK_MENU_BUTTON(profileSave));
        gtk_alert_dialog_choose(alert, GTK_WINDOW(window), nullptr, +[](GObject* source, GAsyncResult* result, gpointer data) {
            std::unique_ptr<Removal> removal(static_cast<Removal*>(data));
            if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, nullptr) == 1)
                removal->owner->removeProfile(removal->id);
        }, removal);
        g_object_unref(alert);
    }

    void removeProfile(const std::string& id) {
        if (busy || !profileStoreReady) return;
        auto found = std::find_if(profiles.begin(), profiles.end(), [&](const auto& profile) { return profile.id == id; });
        if (found == profiles.end()) return;
        auto profile = *found;
        auto index = static_cast<size_t>(found - profiles.begin());
        auto saved = std::make_shared<std::vector<SavedConnection>>(profiles);
        saved->erase(saved->begin() + index);
        perform({}, [saved, profile, workspace = store](const auto&, const auto&) {
            Result outcome;
            if (!ProfilePasswords::saveProfiles(workspace, *saved, {}, profile.credentialKeys()))
                outcome.connectionLabel = " A credential could not be removed from the desktop keyring.";
            return outcome;
        }, [this, saved, profile, index](Result outcome) {
            sessionProfilePasswords.remove(profile.id);
            connectionFailures.erase(profile.id);
            retryPassword.erase(profile.id);
            const auto currentSelection = gtk_drop_down_get_selected(GTK_DROP_DOWN(profilePicker));
            const auto removedSelection = index + 1;
            syncingProfileNames = true;
            profiles = std::move(*saved);
            gtk_string_list_remove(profileNames(), index + 1);
            if (currentSelection != GTK_INVALID_LIST_POSITION) {
                gtk_drop_down_set_selected(GTK_DROP_DOWN(profilePicker),
                    currentSelection == removedSelection ? 0 : currentSelection - (currentSelection > removedSelection));
            }
            syncingProfileNames = false;
            if (currentSelection == removedSelection) pickProfile();
            gtk_label_set_text(GTK_LABEL(status), ("Removed saved profile " + profile.name + "." + outcome.connectionLabel).c_str());
        }, {}, "Removing saved profile…");
    }

    void query(bool plan, bool all = false) {
        if (busy || uri.empty()) return;
        auto page = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        if (page < 0) return;
        auto editor = queryTabs[page].editor;
        auto source = editorContents(editor);
        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
        GtkTextIter start, end;
        SQLLanguage::StatementRange selection{0, source.size()};
        if (!all) {
            selection = SQLLanguage::currentRange(source, editorCaret(editor, source)).value_or(SQLLanguage::StatementRange{0, 0});
        }
        if (!all && gtk_text_buffer_get_selection_bounds(buffer, &start, &end)) {
            std::unique_ptr<char, decltype(&g_free)> picked(gtk_text_buffer_get_text(buffer, &start, &end, false), g_free);
            if (!SQLLanguage::trim(picked.get()).empty()) {
                const auto offset = static_cast<size_t>(g_utf8_offset_to_pointer(source.c_str(),
                    gtk_text_iter_get_offset(&start)) - source.c_str());
                selection = {offset, offset + std::char_traits<char>::length(picked.get())};
            }
        }
        auto sql = source.substr(selection.start, selection.end - selection.start);
        auto ranges = SQLLanguage::statementRanges(sql);
        std::vector<std::string> statements;
        for (auto& range : ranges) {
            range.start += selection.start;
            range.end += selection.start;
            statements.push_back(source.substr(range.start, range.end - range.start));
        }
        if (statements.empty()) {
            gtk_label_set_text(GTK_LABEL(status), "Place the caret in a statement or select SQL to run.");
            return;
        }
        if (plan && statements.size() > 1) {
            gtk_label_set_text(GTK_LABEL(status), "Select one statement to explain.");
            return;
        }
        const std::string_view prefix = plan ? "EXPLAIN (VERBOSE, FORMAT JSON)\n" : "";
        auto diagnose = sqlDiagnostic(editor, std::move(source), std::move(ranges), prefix.size());
        if (!plan && !gtk_check_button_get_active(GTK_CHECK_BUTTON(readOnlySQL))) {
            reviewSQL(page, std::move(sql), std::move(statements), std::move(diagnose));
            return;
        }
        const bool batchMode = !plan && (all || statements.size() > 1);
        if (plan) statements.front().insert(0, prefix);
        auto batch = std::make_shared<std::vector<Result>>();
        auto cancellation = std::make_shared<SQLCancellation>();
        const auto started = g_get_monotonic_time();
        perform(uri, [batch, batchMode, cancellation, statements = std::move(statements)](const auto& address, const auto& credential) {
                *batch = Database(address, credential).readBatch(statements, cancellation.get(), !batchMode);
                return Result{};
            }, [this, page, batch, plan, sql, batchMode, started](Result) {
                recordQuery(sql, plan, *batch, (g_get_monotonic_time() - started) / G_TIME_SPAN_MILLISECOND);
                auto& tab = queryTabs[page];
                if (plan) {
                    const auto& rows = batch->front().rows;
                    tab.plans.push_back(std::make_shared<PostgresPlan>(rows.empty() || rows.front().empty() ? "" : rows.front().front()));
                    tab.selectedPlan = tab.plans.size() - 1;
                } else {
                    tab.plans.clear();
                    tab.selectedPlan.reset();
                    if (batchMode) {
                        tab.batch = std::move(*batch);
                        tab.selectedResult = tab.batch.size() - 1;
                    } else {
                        tab.batch.clear();
                        tab.selectedResult = 0;
                        tab.result = std::move(batch->front());
                        tab.heading = "Query results";
                    }
                }
                showTab(page);
            }, password, plan ? "Reading planner estimates…" : batchMode ? "Running read-only statement batch…" : "Running read-only SQL…",
            cancellation, std::move(diagnose));
    }

    void reviewSQL(int page, std::string sql, std::vector<std::string> statements, SQLDiagnostic diagnose) {
        auto modal = queryWindow("Execute with writes enabled?", 600, 380);
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(body, 12);
        gtk_box_append(GTK_BOX(body), label(gtk_label_get_text(GTK_LABEL(endpoint))));
        if (activeProduction) gtk_box_append(GTK_BOX(body), label("Production connection"));
        gtk_box_append(GTK_BOX(body), label("DB Cowboy will commit these statements in one transaction if all succeed."));
        auto preview = gtk_text_view_new();
        gtk_text_view_set_editable(GTK_TEXT_VIEW(preview), false);
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(preview), true);
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(preview)), sql.c_str(), -1);
        gtk_box_append(GTK_BOX(body), scroller(preview));
        auto actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_halign(actions, GTK_ALIGN_END);
        auto cancel = gtk_button_new_with_label("Cancel");
        auto apply = gtk_button_new_with_label("Execute & commit");
        gtk_widget_add_css_class(apply, "destructive-action");
        gtk_box_append(GTK_BOX(actions), cancel);
        gtk_box_append(GTK_BOX(actions), apply);
        gtk_box_append(GTK_BOX(body), actions);
        gtk_window_set_child(GTK_WINDOW(modal), body);
        gtk_window_set_focus(GTK_WINDOW(modal), cancel);
        g_signal_connect_swapped(cancel, "clicked", G_CALLBACK(gtk_window_destroy), modal);
        struct Review {
            Workspace* owner;
            GtkWidget* modal;
            int page;
            std::string sql;
            std::vector<std::string> statements;
            SQLDiagnostic diagnose;
        };
        auto review = new Review{this, modal, page, std::move(sql), std::move(statements), std::move(diagnose)};
        g_object_set_data_full(G_OBJECT(apply), "write-review", review, +[](gpointer data) { delete static_cast<Review*>(data); });
        g_signal_connect(apply, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto& review = *static_cast<Review*>(data);
            review.owner->runReviewedSQL(review.page, std::move(review.sql), std::move(review.statements), std::move(review.diagnose));
            gtk_window_destroy(GTK_WINDOW(review.modal));
        }), review);
        gtk_window_present(GTK_WINDOW(modal));
    }

    void runReviewedSQL(int page, std::string sql, std::vector<std::string> statements, SQLDiagnostic diagnose) {
        if (busy || uri.empty() || gtk_check_button_get_active(GTK_CHECK_BUTTON(readOnlySQL))) return;
        auto batch = std::make_shared<std::vector<Result>>();
        auto cancellation = std::make_shared<SQLCancellation>();
        const auto started = g_get_monotonic_time();
        perform(uri, [batch, cancellation, statements = std::move(statements)](const auto& address, const auto& credential) {
            *batch = Database::writeBatch(address, credential, statements, cancellation.get());
            return Result{};
        }, [this, page, batch, sql = std::move(sql), started](Result) {
            recordQuery(sql, false, *batch, (g_get_monotonic_time() - started) / G_TIME_SPAN_MILLISECOND);
            queryTabs[page].batch = std::move(*batch);
            queryTabs[page].plans.clear();
            queryTabs[page].selectedPlan.reset();
            queryTabs[page].selectedResult = queryTabs[page].batch.size() - 1;
            showTab(page);
            auto count = queryTabs[page].batch.size();
            refreshSchema("Committed " + std::to_string(count) + (count == 1 ? " statement." : " statements."));
        }, password, "Executing confirmed SQL…", cancellation, std::move(diagnose));
    }

    SQLDiagnostic sqlDiagnostic(GtkWidget* editor, std::string document,
                                std::vector<SQLLanguage::StatementRange> ranges, size_t prefixLength = 0) {
        return [this, editor, document = std::move(document), ranges = std::move(ranges), prefixLength](const PostgresStatementError& error) {
            const auto position = error.position - static_cast<int>(prefixLength);
            if (position < 1 || !error.statement || *error.statement >= ranges.size() || activeEditor() != editor ||
                editorContents(editor) != document) return;
            const auto range = ranges[*error.statement];
            const auto characters = g_utf8_strlen(document.data() + range.start, range.end - range.start);
            if (position - 1 > characters) return;
            const auto offset = g_utf8_strlen(document.data(), range.start) + position - 1;
            auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
            GtkTextIter start, end;
            gtk_text_buffer_get_iter_at_offset(buffer, &start, offset);
            end = start;
            if (position - 1 < characters) gtk_text_iter_forward_char(&end);
            gtk_text_buffer_select_range(buffer, &start, &end);
            gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(editor), gtk_text_buffer_get_insert(buffer));
            gtk_widget_grab_focus(editor);
        };
    }

    static size_t editorCaret(GtkWidget* editor, const std::string& text) {
        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
        GtkTextIter position;
        gtk_text_buffer_get_iter_at_mark(buffer, &position, gtk_text_buffer_get_insert(buffer));
        return static_cast<size_t>(g_utf8_offset_to_pointer(text.c_str(), gtk_text_iter_get_offset(&position)) - text.c_str());
    }

    GtkWidget* activeEditor() const {
        auto page = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        return page >= 0 && static_cast<size_t>(page) < queryTabs.size() ? queryTabs[page].editor : nullptr;
    }

    void formatSQL() {
        auto editor = activeEditor();
        if (busy || !editor) return;
        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
        GtkTextIter start, end;
        const auto selected = gtk_text_buffer_get_selection_bounds(buffer, &start, &end);
        if (!selected) gtk_text_buffer_get_bounds(buffer, &start, &end);
        std::unique_ptr<char, decltype(&g_free)> sql(gtk_text_buffer_get_text(buffer, &start, &end, false), g_free);
        auto formatted = SQLLanguage::format(sql.get());
        if (formatted == sql.get()) return;
        const auto offset = gtk_text_iter_get_offset(&start);
        gtk_text_buffer_begin_user_action(buffer);
        gtk_text_buffer_delete(buffer, &start, &end);
        gtk_text_buffer_insert(buffer, &start, formatted.c_str(), -1);
        if (selected) {
            gtk_text_buffer_get_iter_at_offset(buffer, &end, offset);
            gtk_text_buffer_select_range(buffer, &start, &end);
        } else gtk_text_buffer_place_cursor(buffer, &start);
        gtk_text_buffer_end_user_action(buffer);
    }

    void completeSQL() {
        auto editor = activeEditor();
        if (busy || !editor) return;
        auto source = editorContents(editor);
        auto caret = editorCaret(editor, source);
        auto context = SQLLanguage::completionContext(source, caret);
        if (!context) {
            gtk_label_set_text(GTK_LABEL(status), "Place the caret outside a quoted value or comment.");
            return;
        }
        auto prefix = source.substr(context->start, caret - context->start);
        if (uri.empty()) {
            showCompletions(editor, source, context->start, caret,
                context->qualifier.empty() ? SQLLanguage::complete(prefix, {}) : std::vector<SQLLanguage::Suggestion>{});
            return;
        }
        execute(uri, [prefix, qualifier = context->qualifier](Database& db) { return db.completions(prefix, qualifier); },
            [this, editor, source, start = context->start, caret, prefix, qualified = !context->qualifier.empty()](Result result) {
                std::vector<SQLLanguage::Suggestion> catalog;
                for (const auto& row : result.rows)
                    catalog.push_back({row[0], row[1], row[2]});
                showCompletions(editor, source, start, caret, qualified ? catalog : SQLLanguage::complete(prefix, catalog));
            });
    }

    void showCompletions(GtkWidget* editor, const std::string& source, size_t start, size_t end,
                         const std::vector<SQLLanguage::Suggestion>& suggestions) {
        auto dialog = gtk_window_new();
        gtk_window_set_title(GTK_WINDOW(dialog), "SQL completions");
        gtk_window_set_transient_for(GTK_WINDOW(dialog), GTK_WINDOW(window));
        gtk_window_set_destroy_with_parent(GTK_WINDOW(dialog), true);
        gtk_window_set_modal(GTK_WINDOW(dialog), true);
        gtk_window_set_default_size(GTK_WINDOW(dialog), 510, 350);
        auto list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        pad(list, 12);
        gtk_window_set_child(GTK_WINDOW(dialog), scroller(list));
        if (suggestions.empty()) gtk_box_append(GTK_BOX(list), label("No matches."));
        for (const auto& suggestion : suggestions) {
            auto button = gtk_button_new_with_label((suggestion.label + "  ·  " + suggestion.kind).c_str());
            gtk_box_append(GTK_BOX(list), button);
            struct Insert {
                GtkWidget* dialog;
                GtkWidget* editor;
                std::string source, insertion;
                size_t start, end;
            };
            auto item = new Insert{dialog, editor, source, suggestion.insertion, start, end};
            g_signal_connect_data(button, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
                auto action = static_cast<Insert*>(data);
                if (editorContents(action->editor) == action->source) {
                    auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(action->editor));
                    GtkTextIter from;
                    GtkTextIter to;
                    gtk_text_buffer_get_iter_at_offset(buffer, &from, g_utf8_strlen(action->source.c_str(), action->start));
                    gtk_text_buffer_get_iter_at_offset(buffer, &to, g_utf8_strlen(action->source.c_str(), action->end));
                    gtk_text_buffer_begin_user_action(buffer);
                    gtk_text_buffer_delete(buffer, &from, &to);
                    gtk_text_buffer_insert(buffer, &from, action->insertion.c_str(), -1);
                    gtk_text_buffer_place_cursor(buffer, &from);
                    gtk_text_buffer_end_user_action(buffer);
                }
                gtk_window_destroy(GTK_WINDOW(action->dialog));
            }), item, +[](gpointer data, GClosure*) { delete static_cast<Insert*>(data); }, G_CONNECT_DEFAULT);
        }
        gtk_window_present(GTK_WINDOW(dialog));
    }

    void recordQuery(const std::string& sql, bool plan, const std::vector<Result>& results, gint64 elapsedMilliseconds) {
        const auto rows = std::accumulate(results.begin(), results.end(), 0, [](int total, const Result& result) {
            return total + static_cast<int>(result.rows.size());
        });
        history.insert(history.begin(), {sql, plan, g_get_real_time(), rows, elapsedMilliseconds});
        if (history.size() > 100) history.pop_back();
        queueSave();
    }

    struct ActivityPanel {
        Workspace* owner{};
        GtkWindow* modal{};
        GtkWidget *scope{}, *search{}, *entries{}, *historySummary{}, *clear{}, *confirm{}, *confirmText{}, *error{};
        GtkWidget *sessionViewport{}, *sessionSummary{}, *sessionError{}, *refresh{};
        std::string historyScope;
        std::vector<StoredQueryHistory> archived;
        bool allHistoryReadable = true;

        bool allConnections() const { return gtk_drop_down_get_selected(GTK_DROP_DOWN(scope)) == 1; }
    };

    static std::string activityTime(gint64 timestamp, const char* format) {
        std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> time(
            g_date_time_new_from_unix_local(timestamp / G_USEC_PER_SEC), g_date_time_unref);
        if (!time) return {};
        std::unique_ptr<char, decltype(&g_free)> formatted(g_date_time_format(time.get(), format), g_free);
        return formatted ? formatted.get() : "";
    }

    void renderActivityHistory(ActivityPanel& panel) {
        while (auto row = gtk_widget_get_first_child(panel.entries)) gtk_box_remove(GTK_BOX(panel.entries), row);
        const auto filter = ResultGridOptions::fold(SQLLanguage::trim(gtk_editable_get_text(GTK_EDITABLE(panel.search))));
        const auto all = panel.allConnections();
        std::vector<std::pair<const SQLHistoryEntry*, std::string>> entries;
        for (const auto& entry : history) entries.emplace_back(&entry, panel.historyScope);
        if (all) {
            for (const auto& group : panel.archived) {
                const auto profile = std::ranges::find(profiles, group.profileId, &SavedConnection::id);
                const auto name = profile != profiles.end() ? profile->name :
                    (group.profileId.empty() ? "Scratch workspace" : "Removed connection");
                for (const auto& entry : group.entries) entries.emplace_back(&entry, name);
            }
            std::ranges::stable_sort(entries, std::greater{}, [](const auto& item) { return item.first->timestamp; });
        }
        size_t shown = 0;
        for (const auto& [item, source] : entries) {
            const auto& entry = *item;
            if (!filter.empty() && ResultGridOptions::fold(entry.sql).find(filter) == std::string::npos &&
                (!all || ResultGridOptions::fold(source).find(filter) == std::string::npos)) continue;
            auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
            auto text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
            gtk_widget_set_hexpand(text, true);
            auto preview = label(entry.sql);
            gtk_label_set_single_line_mode(GTK_LABEL(preview), true);
            gtk_label_set_ellipsize(GTK_LABEL(preview), PANGO_ELLIPSIZE_END);
            gtk_widget_set_tooltip_text(preview, entry.sql.c_str());
            gtk_widget_add_css_class(preview, "monospace");
            gtk_box_append(GTK_BOX(text), preview);
            auto detail = entry.explained ? std::string("Estimated plan") : entry.rows >= 0 ?
                std::to_string(entry.rows) + " rows" : "Query";
            if (all) detail = source + " · " + detail;
            if (entry.timestamp) detail += " · " + activityTime(entry.timestamp, "%x %X");
            if (entry.elapsedMilliseconds) detail += " · " + std::to_string(*entry.elapsedMilliseconds) + " ms";
            auto metadata = label(detail);
            gtk_widget_add_css_class(metadata, "dim-label");
            gtk_box_append(GTK_BOX(text), metadata);
            gtk_box_append(GTK_BOX(row), text);
            actionButton(row, "Open in new tab", [this, sql = entry.sql, modal = panel.modal] {
                gtk_window_destroy(modal);
                switchHome(false);
                addTab(SQLDraft{"From history", sql});
                gtk_widget_grab_focus(queryTabs.back().editor);
            });
            gtk_box_append(GTK_BOX(panel.entries), row);
            ++shown;
        }
        if (shown == 0) gtk_box_append(GTK_BOX(panel.entries), label(entries.empty() ?
            "Run a query to start your history." : "No queries match this search."));
        const auto summary = (all ? "All connections" : panel.historyScope) + " · " +
            std::to_string(shown) + " of " + std::to_string(entries.size()) + " entries";
        gtk_label_set_text(GTK_LABEL(panel.historySummary), summary.c_str());
        gtk_widget_set_sensitive(panel.clear, !entries.empty() && workspaceWritable && (!all || panel.allHistoryReadable));
    }

    void reloadActivityHistory(ActivityPanel& panel) {
        try {
            panel.archived = store.otherQueryHistories(activeProfile);
            panel.allHistoryReadable = true;
        } catch (const std::exception& error) {
            panel.archived.clear();
            panel.allHistoryReadable = false;
            if (!*gtk_label_get_text(GTK_LABEL(panel.error)))
                gtk_label_set_text(GTK_LABEL(panel.error), error.what());
        }
    }

    static void renderActivitySessions(ActivityPanel& panel, const Result& result) {
        const auto counts = result.sessionCounts();
        std::string summary = std::to_string(counts.total) + " sessions · " + std::to_string(counts.active) +
            " active · " + std::to_string(counts.idle) + " idle · " + std::to_string(counts.waiting) + " waiting on locks";
        summary += "\nSnapshot at " + activityTime(g_get_real_time(), "%X") + " · Visibility follows your database role.";
        if (result.truncated) summary += " Only the first 200 rows are shown.";
        gtk_label_set_text(GTK_LABEL(panel.sessionSummary), summary.c_str());
        if (result.rows.empty()) {
            gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(panel.sessionViewport), label("No other sessions are visible to this role."));
            return;
        }
        auto grid = gtk_grid_new();
        gtk_grid_set_row_spacing(GTK_GRID(grid), 7);
        gtk_grid_set_column_spacing(GTK_GRID(grid), 14);
        for (size_t column = 0; column < result.columns.size(); ++column) {
            auto heading = label(result.columns[column]);
            gtk_widget_add_css_class(heading, "heading");
            gtk_grid_attach(GTK_GRID(grid), heading, column, 0, 1, 1);
        }
        for (size_t row = 0; row < result.rows.size(); ++row) {
            for (size_t column = 0; column < result.rows[row].size(); ++column) {
                const auto value = result.isNull(row, column) ? "—" : result.rows[row][column];
                auto cell = label(value);
                gtk_label_set_single_line_mode(GTK_LABEL(cell), true);
                gtk_label_set_ellipsize(GTK_LABEL(cell), PANGO_ELLIPSIZE_END);
                gtk_label_set_max_width_chars(GTK_LABEL(cell), 48);
                gtk_label_set_selectable(GTK_LABEL(cell), true);
                gtk_widget_set_tooltip_text(cell, value.c_str());
                gtk_grid_attach(GTK_GRID(grid), cell, column, row + 1, 1, 1);
            }
        }
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(panel.sessionViewport), grid);
    }

    void refreshActivity(ActivityPanel& panel) {
        if (uri.empty() || !gtk_widget_is_sensitive(panel.refresh)) return;
        struct Read {
            GApplication* app;
            std::string address, password, error;
            std::shared_ptr<SshTunnel> tunnel;
            Result result;
        };
        auto request = new Read{G_APPLICATION(app), uri, password, {}, tunnel, {}};
        gtk_widget_set_sensitive(panel.refresh, false);
        gtk_button_set_label(GTK_BUTTON(panel.refresh), "Reading sessions…");
        gtk_label_set_text(GTK_LABEL(panel.sessionError), "");
        g_application_hold(request->app);
        auto task = g_task_new(panel.modal, nullptr, +[](GObject* source, GAsyncResult* async, gpointer data) {
            auto task = G_TASK(async);
            auto request = static_cast<Read*>(g_task_get_task_data(task));
            auto& panel = *static_cast<ActivityPanel*>(data);
            if (gtk_widget_get_visible(GTK_WIDGET(source)) && !gtk_widget_in_destruction(GTK_WIDGET(source))) {
                gtk_widget_set_sensitive(panel.refresh, true);
                gtk_button_set_label(GTK_BUTTON(panel.refresh), "Refresh sessions");
                if (request->error.empty()) renderActivitySessions(panel, request->result);
                else gtk_label_set_text(GTK_LABEL(panel.sessionError), request->error.c_str());
            }
            g_application_release(request->app);
        }, &panel);
        g_task_set_task_data(task, request, +[](gpointer data) { delete static_cast<Read*>(data); });
        g_task_run_in_thread(task, +[](GTask* task, gpointer, gpointer data, GCancellable*) {
            auto& request = *static_cast<Read*>(data);
            try { request.result = Database(request.address, request.password).query(Database::sessions); }
            catch (const std::exception& error) { request.error = error.what(); }
            g_task_return_boolean(task, request.error.empty());
        });
        g_object_unref(task);
    }

    GtkWidget* showActivity(bool historyOnly) {
        if (busy) return nullptr;
        rememberWorkspaceOutput(WorkspaceOutput::activity);
        auto modal = queryWindow("Activity", 820, 535);
        auto panel = new ActivityPanel{this, GTK_WINDOW(modal)};
        g_object_set_data_full(G_OBJECT(modal), "activity-panel", panel, +[](gpointer data) {
            delete static_cast<ActivityPanel*>(data);
        });
        const auto profile = std::ranges::find(profiles, activeProfile, &SavedConnection::id);
        panel->historyScope = profile != profiles.end() ? profile->name :
            (activeProfile.empty() ? "Scratch workspace" : "Previous workspace");
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(body, 14);
        gtk_window_set_child(panel->modal, body);
        auto heading = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        auto title = label("Activity");
        gtk_widget_add_css_class(title, "title-2");
        gtk_widget_set_hexpand(title, true);
        gtk_box_append(GTK_BOX(heading), title);
        actionButton(heading, "Done", [window = panel->modal] { gtk_window_destroy(window); });
        gtk_box_append(GTK_BOX(body), heading);
        auto tabs = gtk_notebook_new();
        gtk_widget_set_vexpand(tabs, true);
        gtk_box_append(GTK_BOX(body), tabs);

        auto sessions = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(sessions, 10);
        auto tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        auto endpointTitle = label(uri.empty() ? "Connect to PostgreSQL to inspect its sessions." : gtk_label_get_text(GTK_LABEL(endpoint)));
        gtk_widget_set_hexpand(endpointTitle, true);
        gtk_box_append(GTK_BOX(tools), endpointTitle);
        panel->refresh = actionButton(tools, "Refresh sessions", [this, panel] { refreshActivity(*panel); });
        gtk_widget_set_sensitive(panel->refresh, !uri.empty());
        gtk_box_append(GTK_BOX(sessions), tools);
        panel->sessionSummary = label(uri.empty() ? "" : "Refresh to take a snapshot of visible PostgreSQL sessions.");
        gtk_label_set_wrap(GTK_LABEL(panel->sessionSummary), true);
        gtk_box_append(GTK_BOX(sessions), panel->sessionSummary);
        panel->sessionError = label("");
        gtk_label_set_wrap(GTK_LABEL(panel->sessionError), true);
        gtk_label_set_selectable(GTK_LABEL(panel->sessionError), true);
        gtk_box_append(GTK_BOX(sessions), panel->sessionError);
        panel->sessionViewport = gtk_scrolled_window_new();
        gtk_widget_set_vexpand(panel->sessionViewport, true);
        gtk_box_append(GTK_BOX(sessions), panel->sessionViewport);
        gtk_notebook_append_page(GTK_NOTEBOOK(tabs), sessions, label("Server sessions"));

        auto queries = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(queries, 10);
        auto filters = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        const char* scopes[] = {"Current connection", "All connections", nullptr};
        panel->scope = gtk_drop_down_new_from_strings(scopes);
        gtk_accessible_update_property(GTK_ACCESSIBLE(panel->scope), GTK_ACCESSIBLE_PROPERTY_LABEL, "History scope", -1);
        gtk_box_append(GTK_BOX(filters), panel->scope);
        panel->search = gtk_search_entry_new();
        gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(panel->search), "Search query history");
        gtk_accessible_update_property(GTK_ACCESSIBLE(panel->search), GTK_ACCESSIBLE_PROPERTY_LABEL, "Search query history", -1);
        gtk_widget_set_hexpand(panel->search, true);
        gtk_box_append(GTK_BOX(filters), panel->search);
        panel->clear = actionButton(filters, "Clear history…", [panel] {
            const auto prompt = panel->allConnections() ? "Clear query history from all connections and the scratch workspace?" :
                "Clear all query history for " + panel->historyScope + "?";
            gtk_label_set_text(GTK_LABEL(panel->confirmText), prompt.c_str());
            gtk_revealer_set_reveal_child(GTK_REVEALER(panel->confirm), true);
        });
        gtk_box_append(GTK_BOX(queries), filters);
        panel->confirm = gtk_revealer_new();
        auto confirm = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        panel->confirmText = label("");
        gtk_label_set_wrap(GTK_LABEL(panel->confirmText), true);
        gtk_widget_set_hexpand(panel->confirmText, true);
        gtk_box_append(GTK_BOX(confirm), panel->confirmText);
        actionButton(confirm, "Cancel", [panel] { gtk_revealer_set_reveal_child(GTK_REVEALER(panel->confirm), false); });
        auto clear = actionButton(confirm, "Clear history", [this, panel] {
            gtk_revealer_set_reveal_child(GTK_REVEALER(panel->confirm), false);
            gtk_label_set_text(GTK_LABEL(panel->error), "");
            try {
                if (!workspaceWritable) throw std::runtime_error("The query history file could not be read.");
                const auto others = panel->allConnections() ? store.otherQueryHistories(activeProfile) :
                    std::vector<StoredQueryHistory>{};
                store.saveWorkspace(activeProfile, workspaceSnapshot({}));
                history.clear();
                updateHome();
                size_t failed = 0;
                for (const auto& group : others) {
                    try { store.clearStoredQueryHistory(group.profileId); }
                    catch (const std::exception&) { ++failed; }
                }
                if (failed) throw std::runtime_error("Could not clear history for " + std::to_string(failed) + " workspaces.");
            } catch (const std::exception& error) {
                gtk_label_set_text(GTK_LABEL(panel->error), error.what());
            }
            if (panel->allConnections()) reloadActivityHistory(*panel);
            renderActivityHistory(*panel);
        });
        gtk_widget_add_css_class(clear, "destructive-action");
        gtk_revealer_set_child(GTK_REVEALER(panel->confirm), confirm);
        gtk_box_append(GTK_BOX(queries), panel->confirm);
        panel->historySummary = label("");
        gtk_box_append(GTK_BOX(queries), panel->historySummary);
        panel->error = label("");
        gtk_label_set_wrap(GTK_LABEL(panel->error), true);
        gtk_label_set_selectable(GTK_LABEL(panel->error), true);
        gtk_box_append(GTK_BOX(queries), panel->error);
        panel->entries = gtk_box_new(GTK_ORIENTATION_VERTICAL, 7);
        gtk_box_append(GTK_BOX(queries), scroller(panel->entries));
        gtk_notebook_append_page(GTK_NOTEBOOK(tabs), queries, label("Query history"));
        gtk_notebook_set_current_page(GTK_NOTEBOOK(tabs), historyOnly ? 1 : 0);
        g_signal_connect_swapped(panel->search, "changed", G_CALLBACK(+[](ActivityPanel* panel) {
            panel->owner->renderActivityHistory(*panel);
        }), panel);
        g_signal_connect(panel->scope, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto& panel = *static_cast<ActivityPanel*>(data);
            gtk_revealer_set_reveal_child(GTK_REVEALER(panel.confirm), false);
            gtk_label_set_text(GTK_LABEL(panel.error), "");
            if (panel.allConnections()) panel.owner->reloadActivityHistory(panel);
            panel.owner->renderActivityHistory(panel);
        }), panel);
        renderActivityHistory(*panel);
        gtk_window_present(panel->modal);
        if (!historyOnly) refreshActivity(*panel);
        return modal;
    }

    void showCatalogue(std::string heading, const char* statement) {
        if (uri.empty()) return;
        execute(uri, [statement](Database& db) {
            return db.query(statement);
        }, [this, heading = std::move(heading)](Result result) {
            switchHome(false);
            gtk_label_set_text(GTK_LABEL(title), heading.c_str());
            show(std::move(result));
        });
    }

    void openExtensions(std::string notice = {}) {
        if (busy) return;
        auto modal = showExtensionInventory({}, notice, false);
        if (!uri.empty()) refreshExtensionInventory(GTK_WINDOW(modal), std::move(notice));
    }

    struct VectorPanel {
        Workspace* owner;
        GWeakRef window;
        bool closed = false;
        GtkWidget *column, *scope, *search, *metric, *load, *find, *coverage, *sample, *neighbors, *notice;
        GtkWidget *health{}, *labels{}, *colorPicker{}, *metadataButton{};
        GtkWidget* draftIndex{};
        GtkWidget *fingerprints{}, *focusFingerprint{}, *referenceFingerprint{}, *referenceFingerprintRow{};
        GtkWidget *display, *details, *visualization;
        GtkWidget *experiments, *quality, *targetSpace, *loadMatches, *counterpart, *compare, *qualityOutput, *pipelineOutput;
        GtkWidget *investigationMenu, *investigationName, *saveInvestigation, *savedInvestigations, *pin, *clearPin, *pinSummary;
        GtkWidget *previousFocus{}, *pastedVector{}, *sampleHeading{}, *exploreNeighbors{}, *findInView{};
        GtkWidget* dimensionPicker{};
        std::vector<VectorColumnInfo> columns;
        std::vector<VectorLens::Dimension> dimensions;
        VectorInspection inspection;
        VectorColorGroups colors;
        std::vector<std::string> colorKeys;
        std::string colorBy;
        std::vector<std::string> otherSpaces;
        Result candidates;
        bool changing = false;
        bool working = false;
        bool sampleLoaded = false;
        bool neighborsLoaded = false;
        Result rankedNeighbors;
        std::optional<VectorRankedSearch> neighborSearch, rankedSearch;
        guint investigationTimer = 0;
        std::optional<size_t> pinnedRow;
        std::optional<int> focusedRow;
        std::vector<int> focusHistory;
        std::string profileID;
        VectorInvestigations investigations;
        bool investigationsWritable = true;
        ~VectorPanel() {
            if (investigationTimer) g_source_remove(investigationTimer);
            g_weak_ref_clear(&window);
        }

        void clearNeighbors() {
            neighborsLoaded = false;
            rankedNeighbors = {};
            neighborSearch.reset();
            gtk_widget_set_sensitive(exploreNeighbors, false);
            while (auto child = gtk_widget_get_first_child(neighbors)) gtk_box_remove(GTK_BOX(neighbors), child);
        }

        const std::vector<std::string>* anchor() const {
            auto row = gtk_list_box_get_selected_row(GTK_LIST_BOX(sample));
            if (!row) return nullptr;
            auto index = gtk_list_box_row_get_index(row);
            return index >= 0 && static_cast<size_t>(index) < inspection.rows.rows.size() ? &inspection.rows.rows[index] : nullptr;
        }

        bool hasPastedVector() const {
            return editorContents(pastedVector).find_first_not_of(" \t\r\n") != std::string::npos;
        }

        void refreshFind() const {
            gtk_widget_set_sensitive(pastedVector, sampleLoaded && !working);
            gtk_widget_set_sensitive(find, sampleLoaded && !working && (anchor() || hasPastedVector()));
            gtk_widget_set_sensitive(findInView, sampleLoaded && !working && anchor());
        }

        struct FingerprintStrip {
            std::vector<VectorLens::Band> bands;
            double magnitude;
        };

        static GtkWidget* fingerprintStrip(const char* title, GtkWidget* parent) {
            gtk_box_append(GTK_BOX(parent), label(title));
            auto area = gtk_drawing_area_new();
            gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(area), 14);
            gtk_widget_set_has_tooltip(area, true);
            gtk_accessible_update_property(GTK_ACCESSIBLE(area), GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
            gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(area), +[](GtkDrawingArea* area, cairo_t* cr, int width, int height, gpointer) {
                auto strip = static_cast<FingerprintStrip*>(g_object_get_data(G_OBJECT(area), "fingerprint"));
                if (!strip || strip->bands.empty()) return;
                const double step = width / static_cast<double>(strip->bands.size());
                for (size_t index = 0; index < strip->bands.size(); ++index) {
                    const auto mean = strip->bands[index].mean;
                    const auto strength = strip->magnitude > 0 ? std::abs(mean) / strip->magnitude : 0;
                    if (mean < 0) cairo_set_source_rgba(cr, .86, .46, .19, .18 + .82 * strength);
                    else cairo_set_source_rgba(cr, .16, .58, .56, .18 + .82 * strength);
                    cairo_rectangle(cr, step * index, 0, std::max(0.0, step - 1), height);
                    cairo_fill(cr);
                }
            }, nullptr, nullptr);
            g_signal_connect(area, "query-tooltip", G_CALLBACK(+[](GtkWidget* area, int x, int, gboolean keyboard, GtkTooltip* tooltip, gpointer) -> gboolean {
                auto strip = static_cast<FingerprintStrip*>(g_object_get_data(G_OBJECT(area), "fingerprint"));
                if (!strip || strip->bands.empty()) return false;
                const auto width = gtk_widget_get_width(area);
                if (keyboard || width <= 0 || x < 0 || x >= width) {
                    gtk_tooltip_set_text(tooltip, "Signed mean by component band. Selected and pinned vectors share the same scale.");
                } else {
                    const auto& band = strip->bands[x * strip->bands.size() / width];
                    const auto text = "Components " + std::to_string(band.start + 1) + "–" + std::to_string(band.end) +
                        " · mean " + ResultChart::numeric(band.mean);
                    gtk_tooltip_set_text(tooltip, text.c_str());
                }
                return true;
            }), nullptr);
            gtk_box_append(GTK_BOX(parent), area);
            return area;
        }

        void updateFingerprint(const std::vector<double>& selected, const std::vector<double>& reference) const {
            gtk_widget_set_visible(fingerprints, !selected.empty());
            gtk_widget_set_visible(referenceFingerprintRow, !reference.empty());
            auto focus = VectorLens::fingerprint(selected), pinned = VectorLens::fingerprint(reference);
            double magnitude = 0;
            for (const auto* bands : {&focus, &pinned})
                for (const auto& band : *bands) magnitude = std::max(magnitude, std::abs(band.mean));
            auto update = [magnitude](GtkWidget* area, std::vector<VectorLens::Band> bands) {
                g_object_set_data_full(G_OBJECT(area), "fingerprint", new FingerprintStrip{std::move(bands), magnitude},
                    +[](gpointer data) { delete static_cast<FingerprintStrip*>(data); });
                gtk_widget_queue_draw(area);
            };
            update(focusFingerprint, std::move(focus));
            update(referenceFingerprint, std::move(pinned));
        }

        void refreshPin() const {
            const auto row = anchor();
            const auto index = row ? static_cast<size_t>(row - inspection.rows.rows.data()) : colors.metadata.size();
            gtk_widget_set_sensitive(metadataButton, !working && index < colors.metadata.size() && !colors.metadata[index].empty());
            const bool hasPin = pinnedRow && *pinnedRow < inspection.rows.rows.size();
            const auto a = row ? VectorLens::components((*row)[1]) : std::vector<double>{};
            const auto b = hasPin ? VectorLens::components(inspection.rows.rows[*pinnedRow][1]) : std::vector<double>{};
            updateFingerprint(a, b);
            gtk_widget_set_sensitive(pin, !working && row && (!hasPin || row != &inspection.rows.rows[*pinnedRow]));
            gtk_widget_set_sensitive(clearPin, !working && hasPin);
            if (!hasPin) {
                gtk_label_set_text(GTK_LABEL(pinSummary), "");
                return;
            }
            const auto& reference = inspection.rows.rows[*pinnedRow];
            auto message = "Reference · " + reference[0];
            if (row) {
                if ((*row)[2] != reference[2] || a.empty() || a.size() != b.size()) {
                    message += " · select an embedding in the same space and dimension";
                } else {
                    double l2 = 0;
                    for (size_t i = 0; i < a.size(); ++i) l2 += (a[i] - b[i]) * (a[i] - b[i]);
                    const auto dot = std::inner_product(a.begin(), a.end(), b.begin(), 0.0);
                    const auto norms = std::sqrt(std::inner_product(a.begin(), a.end(), a.begin(), 0.0)) *
                        std::sqrt(std::inner_product(b.begin(), b.end(), b.begin(), 0.0));
                    message += " · cosine " + (norms > 0 ? ResultChart::numeric(std::clamp(dot / norms, -1.0, 1.0)) : "—") +
                        " · L2 " + ResultChart::numeric(std::sqrt(l2));
                }
            }
            gtk_label_set_text(GTK_LABEL(pinSummary), message.c_str());
        }

        static void clearOutput(GtkWidget* box) {
            while (auto child = gtk_widget_get_first_child(box)) gtk_box_remove(GTK_BOX(box), child);
        }

        void refreshExperiments() const {
            const auto row = anchor();
            gtk_widget_set_sensitive(quality, !working && row && (*row)[3] != "NULL");
            gtk_widget_set_sensitive(targetSpace, !working && !otherSpaces.empty());
            auto target = gtk_drop_down_get_selected(GTK_DROP_DOWN(targetSpace));
            gtk_widget_set_sensitive(loadMatches, !working && row && target > 0 && target <= otherSpaces.size());
            gtk_widget_set_sensitive(counterpart, !working && !candidates.rows.empty());
            gtk_widget_set_sensitive(compare, !working && row && gtk_drop_down_get_selected(GTK_DROP_DOWN(counterpart)) < candidates.rows.size());
        }

        void setCandidates(Result result = {}) {
            candidates = std::move(result);
            auto names = gtk_string_list_new(nullptr);
            for (size_t i = 0; i < candidates.rows.size(); ++i) {
                const auto& row = candidates.rows[i];
                auto name = std::to_string(i + 1) + ". " + row[0] + " · " + row[1].substr(0, 52);
                gtk_string_list_append(names, name.c_str());
            }
            gtk_drop_down_set_model(GTK_DROP_DOWN(counterpart), G_LIST_MODEL(names));
            g_object_unref(names);
            gtk_drop_down_set_selected(GTK_DROP_DOWN(counterpart), candidates.rows.size() == 1 ? 0 : GTK_INVALID_LIST_POSITION);
            clearOutput(pipelineOutput);
            refreshExperiments();
        }

        void resetExperiments() {
            const auto row = anchor();
            clearOutput(qualityOutput);
            auto spaces = gtk_string_list_new(nullptr);
            gtk_string_list_append(spaces, "Choose another space");
            otherSpaces.clear();
            if (row && (*row)[4] != "NULL") {
                for (const auto& entry : inspection.scopes.rows) {
                    if (entry[0] == (*row)[2]) continue;
                    gtk_string_list_append(spaces, entry[1].empty() ? "Unlabeled space" : entry[1].c_str());
                    otherSpaces.push_back(entry[0]);
                }
            }
            gtk_drop_down_set_model(GTK_DROP_DOWN(targetSpace), G_LIST_MODEL(spaces));
            g_object_unref(spaces);
            gtk_drop_down_set_selected(GTK_DROP_DOWN(targetSpace), 0);
            setCandidates();
            if (!row) gtk_box_append(GTK_BOX(qualityOutput), label("Select an embedding to run an experiment."));
            else if ((*row)[3] == "NULL") gtk_box_append(GTK_BOX(qualityOutput), label("Search quality requires a readable primary key."));
            if (row && (*row)[4] == "NULL") gtk_box_append(GTK_BOX(pipelineOutput), label("Pipeline comparison requires a readable record or foreign key."));
            else if (row && otherSpaces.empty()) gtk_box_append(GTK_BOX(pipelineOutput), label("This column has one visible embedding space."));
        }

        void clear() {
            sampleLoaded = false;
            gtk_label_set_text(GTK_LABEL(sampleHeading), "Embeddings");
            pinnedRow.reset();
            focusedRow.reset();
            focusHistory.clear();
            gtk_widget_set_sensitive(previousFocus, false);
            inspection.rows = {};
            dimensions.clear();
            gtk_widget_set_visible(dimensionPicker, false);
            inspection.ranked = false;
            rankedSearch.reset();
            colors.fields.clear();
            colorKeys.clear();
            gtk_widget_set_visible(colorPicker, false);
            gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(pastedVector)), "", 0);
            while (auto child = gtk_widget_get_first_child(sample)) gtk_list_box_remove(GTK_LIST_BOX(sample), child);
            clearNeighbors();
            resetExperiments();
            gtk_label_set_text(GTK_LABEL(coverage), "");
            while (auto child = gtk_widget_get_first_child(visualization)) gtk_box_remove(GTK_BOX(visualization), child);
            refreshFind();
            refreshPin();
        }

        void busy(bool value) {
            working = value;
            for (auto widget : {column, metric, investigationMenu})
                gtk_widget_set_sensitive(widget, !value);
            const auto selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(column));
            const bool hasColumn = selected < columns.size();
            const bool explorable = hasColumn && columns[selected].canExplore();
            for (auto widget : {scope, search, load, health, sample, display})
                gtk_widget_set_sensitive(widget, !value && explorable);
            gtk_widget_set_sensitive(labels, !value && !inspection.labels.empty());
            gtk_widget_set_sensitive(colorPicker, !value && explorable);
            gtk_widget_set_sensitive(dimensionPicker, !value && explorable);
            refreshFind();
            gtk_widget_set_sensitive(exploreNeighbors, !value && !rankedNeighbors.rows.empty());
            gtk_widget_set_sensitive(previousFocus, !value && !focusHistory.empty());
            if (hasColumn && !explorable)
                gtk_label_set_text(GTK_LABEL(coverage), "Sparse vector index workspace");
            const bool unindexed = hasColumn && columns[selected].canDraftIndex();
            gtk_widget_set_visible(draftIndex, unindexed);
            gtk_widget_set_sensitive(draftIndex, unindexed && !working);
            refreshExperiments();
            refreshPin();
        }

        bool alive() {
            if (closed) return false;
            auto modal = g_weak_ref_get(&window);
            if (!modal) return false;
            g_object_unref(modal);
            return true;
        }
    };

    bool vectorLabInstalled() const {
        return std::ranges::find(installedDestinations, "vector", &ExtensionInsight::Destination::name) != installedDestinations.end();
    }

    void openVectorLab() {
        if (uri.empty() || busy) return;
        auto inventory = std::make_shared<std::vector<VectorColumnInfo>>();
        auto schema = std::make_shared<std::string>();
        execute(uri, [inventory, schema](Database& db) {
            *inventory = db.vectorInventory(true);
            if (inventory->empty()) {
                const auto extensions = db.extensionInventory();
                const auto installed = std::ranges::find(extensions, "vector", &ExtensionInfo::name);
                if (installed != extensions.end() && !installed->installed.empty()) *schema = installed->schema;
            }
            return Result{};
        }, [this, inventory, schema](Result) {
            if (vectorLabInstalled()) rememberWorkspaceOutput(WorkspaceOutput::vectorLab);
            showVectorLab(std::move(*inventory), *schema);
        });
    }

    void openVectorDraft(const std::string& name, std::string sql) {
        switchHome(false);
        addTab(SQLDraft{name, std::move(sql)});
        gtk_widget_grab_focus(queryTabs.back().editor);
        gtk_label_set_text(GTK_LABEL(status), "Vector SQL draft opened.");
    }

    GtkWidget* showVectorLab(std::vector<VectorColumnInfo> columns, const std::string& extensionSchema = {}) {
        auto modal = queryWindow("Vector Lab", 900, 580);
        auto root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(root, 14);
        gtk_window_set_child(GTK_WINDOW(modal), root);
        auto heading = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_box_append(GTK_BOX(heading), rowdyArt("05-vector-exploration", 48));
        auto identity = label(std::string(gtk_label_get_text(GTK_LABEL(endpoint))) + " · Read-only");
        gtk_widget_set_hexpand(identity, true);
        gtk_box_append(GTK_BOX(heading), identity);
        gtk_box_append(GTK_BOX(root), heading);
        if (columns.empty()) {
            gtk_box_append(GTK_BOX(root), label("No readable pgvector columns were reported."));
            if (!extensionSchema.empty()) actionButton(root, "Draft vector table", [this, modal, extensionSchema] {
                auto owner = this;
                auto sql = Database::vectorTableDraft(extensionSchema);
                gtk_window_destroy(GTK_WINDOW(modal));
                owner->openVectorDraft("Vector table", std::move(sql));
            });
            gtk_window_present(GTK_WINDOW(modal));
            return modal;
        }
        auto panel = std::make_shared<VectorPanel>();
        panel->owner = this;
        panel->columns = std::move(columns);
        if (const auto profile = connectedProfile()) panel->profileID = profile->id;
        g_weak_ref_init(&panel->window, G_OBJECT(modal));
        using PanelRef = std::shared_ptr<VectorPanel>;
        auto handle = new PanelRef(panel);
        g_object_set_data_full(G_OBJECT(modal), "vector-panel", handle,
            +[](gpointer data) { delete static_cast<PanelRef*>(data); });
        g_signal_connect(modal, "close-request", G_CALLBACK(+[](GtkWindow*, gpointer data) -> gboolean {
            const auto& panel = *static_cast<PanelRef*>(data);
            if (panel->working) return true;
            panel->owner->rememberVectorInvestigation(panel);
            panel->closed = true;
            return false;
        }), handle);
        panel->draftIndex = actionButton(heading, "Draft index", [this, panel, modal] {
            if (busy || panel->working) return;
            const auto selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->column));
            if (selected >= panel->columns.size() || !panel->columns[selected].canDraftIndex()) return;
            const auto& column = panel->columns[selected];
            const auto name = "Index " + column.table + "." + column.column;
            const auto metric = static_cast<VectorMetric>(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->metric)));
            auto sql = Database::vectorIndexDraft(column, metric);
            rememberVectorInvestigation(panel);
            panel->closed = true;
            auto owner = this;
            gtk_window_destroy(GTK_WINDOW(modal));
            owner->openVectorDraft(name, std::move(sql));
        });
        panel->investigationMenu = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(panel->investigationMenu), "Investigations");
        auto popover = gtk_popover_new();
        auto management = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        pad(management, 8);
        panel->investigationName = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(panel->investigationName), "Investigation name");
        panel->saveInvestigation = gtk_button_new_with_label("Save investigation");
        panel->savedInvestigations = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
        gtk_box_append(GTK_BOX(management), panel->investigationName);
        gtk_box_append(GTK_BOX(management), panel->saveInvestigation);
        gtk_box_append(GTK_BOX(management), panel->savedInvestigations);
        gtk_popover_set_child(GTK_POPOVER(popover), management);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(panel->investigationMenu), popover);
        gtk_box_append(GTK_BOX(heading), panel->investigationMenu);
        g_signal_connect(popover, "notify::visible", G_CALLBACK(+[](GObject* widget, GParamSpec*, gpointer data) {
            if (!gtk_widget_get_visible(GTK_WIDGET(widget))) return;
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->showSavedInvestigations(panel);
        }), handle);
        g_signal_connect(panel->saveInvestigation, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->saveVectorInvestigation(panel);
        }), handle);
        auto titleBar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        auto names = gtk_string_list_new(nullptr);
        for (const auto& column : panel->columns) gtk_string_list_append(names, column.label().c_str());
        panel->column = gtk_drop_down_new(G_LIST_MODEL(names), nullptr);
        const char* spaces[] = {"All spaces", nullptr};
        panel->scope = gtk_drop_down_new_from_strings(spaces);
        const char* automaticLabels[] = {"Automatic labels", nullptr};
        panel->labels = gtk_drop_down_new_from_strings(automaticLabels);
        gtk_widget_set_sensitive(panel->labels, false);
        gtk_accessible_update_property(GTK_ACCESSIBLE(panel->labels), GTK_ACCESSIBLE_PROPERTY_LABEL, "Embedding labels", -1);
        panel->search = gtk_search_entry_new();
        gtk_accessible_update_property(GTK_ACCESSIBLE(panel->search), GTK_ACCESSIBLE_PROPERTY_LABEL, "Filter labels", -1);
        panel->load = gtk_button_new_with_label("Load sample");
        panel->health = gtk_button_new_with_label("Column health");
        for (auto control : {panel->column, panel->scope, panel->labels, panel->search, panel->load, panel->health})
            gtk_box_append(GTK_BOX(titleBar), control);
        gtk_box_append(GTK_BOX(root), titleBar);
        panel->coverage = label("");
        gtk_box_append(GTK_BOX(root), panel->coverage);
        auto split = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
        gtk_widget_set_vexpand(split, true);
        gtk_paned_set_position(GTK_PANED(split), 400);
        gtk_box_append(GTK_BOX(root), split);
        auto samplePane = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        panel->sampleHeading = label("Embeddings");
        gtk_box_append(GTK_BOX(samplePane), panel->sampleHeading);
        panel->dimensionPicker = gtk_drop_down_new(nullptr, nullptr);
        gtk_accessible_update_property(GTK_ACCESSIBLE(panel->dimensionPicker), GTK_ACCESSIBLE_PROPERTY_LABEL, "Dimensions", -1);
        gtk_widget_set_visible(panel->dimensionPicker, false);
        gtk_box_append(GTK_BOX(samplePane), panel->dimensionPicker);
        panel->sample = gtk_list_box_new();
        gtk_list_box_set_filter_func(GTK_LIST_BOX(panel->sample), +[](GtkListBoxRow* row, gpointer data) -> gboolean {
            const auto& panel = **static_cast<PanelRef*>(data);
            const auto group = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel.dimensionPicker));
            if (panel.dimensions.size() < 2 || group >= panel.dimensions.size()) return true;
            const auto& rows = panel.dimensions[group].rows;
            return std::ranges::binary_search(rows, static_cast<size_t>(gtk_list_box_row_get_index(row)));
        }, handle, nullptr);
        g_signal_connect(panel->dimensionPicker, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            const auto group = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->dimensionPicker));
            if (panel->changing || panel->working || group >= panel->dimensions.size()) return;
            panel->focusHistory.clear();
            gtk_list_box_unselect_all(GTK_LIST_BOX(panel->sample));
            auto first = applyVectorDimension(*panel, group);
            gtk_list_box_select_row(GTK_LIST_BOX(panel->sample), first);
        }), handle);
        gtk_box_append(GTK_BOX(samplePane), scroller(panel->sample));
        auto pins = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        panel->previousFocus = gtk_button_new_from_icon_name("go-previous-symbolic");
        gtk_widget_set_tooltip_text(panel->previousFocus, "Back to the previous focus");
        gtk_accessible_update_property(GTK_ACCESSIBLE(panel->previousFocus), GTK_ACCESSIBLE_PROPERTY_LABEL, "Previous focus", -1);
        gtk_widget_set_sensitive(panel->previousFocus, false);
        gtk_box_append(GTK_BOX(pins), panel->previousFocus);
        g_signal_connect(panel->previousFocus, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            if (panel->working || panel->focusHistory.empty()) return;
            const auto previous = panel->focusHistory.back();
            panel->focusHistory.pop_back();
            panel->focusedRow.reset();
            gtk_list_box_select_row(GTK_LIST_BOX(panel->sample),
                                    gtk_list_box_get_row_at_index(GTK_LIST_BOX(panel->sample), previous));
        }), handle);
        panel->pin = gtk_button_new_with_label("Pin as reference");
        panel->clearPin = gtk_button_new_with_label("Clear pin");
        panel->pinSummary = label("");
        gtk_label_set_wrap(GTK_LABEL(panel->pinSummary), true);
        gtk_box_append(GTK_BOX(pins), panel->pin);
        gtk_box_append(GTK_BOX(pins), panel->clearPin);
        panel->metadataButton = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(panel->metadataButton), "Metadata");
        gtk_box_append(GTK_BOX(pins), panel->metadataButton);
        gtk_menu_button_set_create_popup_func(GTK_MENU_BUTTON(panel->metadataButton), +[](GtkMenuButton* button, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->showVectorMetadata(panel, button);
        }, handle, nullptr);
        gtk_box_append(GTK_BOX(samplePane), pins);
        gtk_box_append(GTK_BOX(samplePane), panel->pinSummary);
        panel->fingerprints = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
        gtk_box_append(GTK_BOX(panel->fingerprints), label("Vector fingerprint"));
        panel->focusFingerprint = VectorPanel::fingerprintStrip("Selected", panel->fingerprints);
        panel->referenceFingerprintRow = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
        panel->referenceFingerprint = VectorPanel::fingerprintStrip("Pinned reference", panel->referenceFingerprintRow);
        gtk_box_append(GTK_BOX(panel->fingerprints), panel->referenceFingerprintRow);
        gtk_box_append(GTK_BOX(samplePane), panel->fingerprints);
        g_signal_connect(panel->pin, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            if (auto row = panel->anchor()) panel->pinnedRow = static_cast<size_t>(row - panel->inspection.rows.rows.data());
            panel->refreshPin();
            panel->owner->scheduleVectorInvestigation(panel);
        }), handle);
        g_signal_connect(panel->clearPin, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->pinnedRow.reset();
            panel->refreshPin();
            panel->owner->scheduleVectorInvestigation(panel);
        }), handle);
        gtk_paned_set_start_child(GTK_PANED(split), samplePane);
        auto neighborPane = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_box_append(GTK_BOX(neighborPane), label("Exact nearest neighbors"));
        gtk_box_append(GTK_BOX(neighborPane), label("Paste vector JSON"));
        panel->pastedVector = gtk_text_view_new();
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(panel->pastedVector), true);
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(panel->pastedVector), GTK_WRAP_CHAR);
        gtk_widget_set_tooltip_text(panel->pastedVector, "Search the selected embedding space using a pasted vector.");
        gtk_accessible_update_property(GTK_ACCESSIBLE(panel->pastedVector), GTK_ACCESSIBLE_PROPERTY_LABEL, "Paste vector JSON", -1);
        auto seedScroll = gtk_scrolled_window_new();
        gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(seedScroll), 56);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(seedScroll), panel->pastedVector);
        gtk_box_append(GTK_BOX(neighborPane), seedScroll);
        auto actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        const char* metrics[] = {"Cosine distance", "L2 distance", "Negative inner product", nullptr};
        panel->metric = gtk_drop_down_new_from_strings(metrics);
        panel->find = gtk_button_new_with_label("Find neighbors");
        panel->exploreNeighbors = gtk_button_new_with_label("Explore results");
        gtk_widget_set_sensitive(panel->exploreNeighbors, false);
        gtk_box_append(GTK_BOX(actions), panel->find);
        gtk_box_append(GTK_BOX(actions), panel->exploreNeighbors);
        g_signal_connect(panel->exploreNeighbors, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->exploreVectorNeighbors(panel);
        }), handle);
        gtk_box_append(GTK_BOX(neighborPane), actions);
        panel->neighbors = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
        gtk_box_append(GTK_BOX(neighborPane), scroller(panel->neighbors));
        g_signal_connect(gtk_text_view_get_buffer(GTK_TEXT_VIEW(panel->pastedVector)), "changed",
                G_CALLBACK(+[](GtkTextBuffer*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->clearNeighbors();
            panel->refreshFind();
            panel->owner->scheduleVectorInvestigation(panel);
        }), handle);
        auto rightPane = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        const char* displays[] = {"Nearest rows", "Constellation", "PCA atlas", "Similarity matrix", "Search experiments", nullptr};
        panel->display = gtk_drop_down_new_from_strings(displays);
        panel->findInView = gtk_button_new_with_label("Find neighbors in view");
        gtk_widget_set_visible(panel->findInView, false);
        g_signal_connect(panel->findInView, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            auto mode = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->display));
            if (mode > 0 && mode < 4) panel->owner->findVectorNeighbors(panel, mode);
        }), handle);
        const char* defaultColors[] = {"Single color", nullptr};
        panel->colorPicker = gtk_drop_down_new_from_strings(defaultColors);
        gtk_accessible_update_property(GTK_ACCESSIBLE(panel->colorPicker), GTK_ACCESSIBLE_PROPERTY_LABEL, "Color by", -1);
        gtk_widget_set_visible(panel->colorPicker, false);
        panel->details = gtk_stack_new();
        gtk_widget_set_vexpand(panel->details, true);
        panel->visualization = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        panel->experiments = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        panel->quality = gtk_button_new_with_label("Check search quality");
        panel->qualityOutput = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        panel->targetSpace = gtk_drop_down_new(nullptr, nullptr);
        gtk_accessible_update_property(GTK_ACCESSIBLE(panel->targetSpace), GTK_ACCESSIBLE_PROPERTY_LABEL, "Other embedding space", -1);
        panel->loadMatches = gtk_button_new_with_label("Find matching embeddings");
        panel->counterpart = gtk_drop_down_new(nullptr, nullptr);
        gtk_accessible_update_property(GTK_ACCESSIBLE(panel->counterpart), GTK_ACCESSIBLE_PROPERTY_LABEL, "Matching embedding", -1);
        panel->compare = gtk_button_new_with_label("Compare nearest records");
        panel->pipelineOutput = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        for (auto widget : {panel->quality, panel->qualityOutput, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL),
                            label("Compare pipelines"), panel->targetSpace, panel->loadMatches, panel->counterpart,
                            panel->compare, panel->pipelineOutput}) gtk_box_append(GTK_BOX(panel->experiments), widget);
        gtk_stack_add_named(GTK_STACK(panel->details), neighborPane, "neighbors");
        gtk_stack_add_named(GTK_STACK(panel->details), panel->visualization, "visualization");
        gtk_stack_add_named(GTK_STACK(panel->details), scroller(panel->experiments), "experiments");
        auto displayActions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_box_append(GTK_BOX(displayActions), panel->display);
        gtk_box_append(GTK_BOX(displayActions), panel->metric);
        gtk_box_append(GTK_BOX(displayActions), panel->findInView);
        gtk_box_append(GTK_BOX(displayActions), panel->colorPicker);
        gtk_box_append(GTK_BOX(rightPane), displayActions);
        gtk_box_append(GTK_BOX(rightPane), panel->details);
        gtk_paned_set_end_child(GTK_PANED(split), rightPane);
        panel->notice = label("Choose a column to inspect.");
        gtk_label_set_wrap(GTK_LABEL(panel->notice), true);
        gtk_box_append(GTK_BOX(root), panel->notice);
        panel->resetExperiments();
        panel->busy(false);
        g_signal_connect(panel->quality, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->checkVectorQuality(panel);
        }), handle);
        g_signal_connect(panel->loadMatches, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->loadVectorCounterparts(panel);
        }), handle);
        g_signal_connect(panel->compare, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->compareVectorPipelines(panel);
        }), handle);
        g_signal_connect(panel->targetSpace, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            (*static_cast<PanelRef*>(data))->setCandidates();
        }), handle);
        g_signal_connect(panel->counterpart, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->clearOutput(panel->pipelineOutput);
            panel->refreshExperiments();
        }), handle);
        g_signal_connect(panel->load, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->inspectVectors(panel);
        }), handle);
        g_signal_connect(panel->health, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->loadVectorHealth(panel);
        }), handle);
        g_signal_connect(panel->find, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->findVectorNeighbors(panel);
        }), handle);
        g_signal_connect(panel->sample, "row-selected", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            if (row) {
                const auto index = gtk_list_box_row_get_index(row);
                if (panel->focusedRow && *panel->focusedRow != index) {
                    if (panel->focusHistory.size() == 50) panel->focusHistory.erase(panel->focusHistory.begin());
                    panel->focusHistory.push_back(*panel->focusedRow);
                }
                panel->focusedRow = index;
            } else panel->focusedRow.reset();
            gtk_widget_set_sensitive(panel->previousFocus, !panel->working && !panel->focusHistory.empty());
            gtk_menu_button_set_popover(GTK_MENU_BUTTON(panel->metadataButton), nullptr);
            if (row && gtk_text_buffer_get_char_count(gtk_text_view_get_buffer(GTK_TEXT_VIEW(panel->pastedVector))) > 0)
                gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(panel->pastedVector)), "", 0);
            panel->refreshFind();
            panel->clearNeighbors();
            panel->resetExperiments();
            panel->refreshPin();
            panel->owner->scheduleVectorInvestigation(panel);
            if (row) panel->owner->updateVectorLens(panel);
        }), handle);
        g_signal_connect(panel->metric, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->clearNeighbors();
            panel->clearOutput(panel->qualityOutput);
            panel->clearOutput(panel->pipelineOutput);
            panel->owner->scheduleVectorInvestigation(panel);
        }), handle);
        g_signal_connect(panel->search, "changed", G_CALLBACK(+[](GtkEditable*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->clearNeighbors();
            panel->clearOutput(panel->qualityOutput);
            panel->owner->scheduleVectorInvestigation(panel);
        }), handle);
        g_signal_connect(panel->display, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->scheduleVectorInvestigation(panel);
            panel->owner->updateVectorLens(panel);
        }), handle);
        g_signal_connect(panel->colorPicker, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            if (panel->changing) return;
            const auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->colorPicker));
            panel->colorBy = index > 0 && index <= panel->colorKeys.size() ? panel->colorKeys[index - 1] : "";
            panel->owner->scheduleVectorInvestigation(panel);
            panel->owner->updateVectorLens(panel);
        }), handle);
        g_signal_connect(panel->column, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            if (panel->changing) return;
            panel->changing = true;
            panel->colorBy.clear();
            panel->inspection = {};
            auto names = gtk_string_list_new(nullptr);
            gtk_string_list_append(names, "All spaces");
            gtk_drop_down_set_model(GTK_DROP_DOWN(panel->scope), G_LIST_MODEL(names));
            g_object_unref(names);
            auto labels = gtk_string_list_new(nullptr);
            gtk_string_list_append(labels, "Automatic labels");
            gtk_drop_down_set_model(GTK_DROP_DOWN(panel->labels), G_LIST_MODEL(labels));
            g_object_unref(labels);
            gtk_widget_set_sensitive(panel->labels, false);
            panel->clear();
            panel->changing = false;
            panel->busy(panel->working);
        }), handle);
        g_signal_connect(panel->scope, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            if (!panel->changing) panel->clear();
        }), handle);
        g_signal_connect(panel->labels, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            if (!panel->changing) panel->owner->inspectVectors(panel);
        }), handle);
        gtk_window_present(GTK_WINDOW(modal));
        if (!panel->profileID.empty()) {
            try {
                panel->investigations = store.vectorInvestigations(panel->profileID);
                if (panel->investigations.last) openVectorInvestigation(panel, *panel->investigations.last);
            } catch (const std::exception& error) {
                panel->investigationsWritable = false;
                gtk_label_set_text(GTK_LABEL(panel->notice), ("Could not read saved investigations. " + std::string(error.what())).c_str());
            }
        }
        return modal;
    }

    void updateVectorLens(const std::shared_ptr<VectorPanel>& panel) {
        if (busy) return;
        auto mode = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->display));
        gtk_widget_set_visible(panel->findInView, mode > 0 && mode < 4);
        gtk_widget_set_visible(panel->colorPicker, (mode == 1 || mode == 2) && !panel->colorKeys.empty());
        gtk_stack_set_visible_child_name(GTK_STACK(panel->details), mode == 0 ? "neighbors" : mode == 4 ? "experiments" : "visualization");
        while (auto child = gtk_widget_get_first_child(panel->visualization)) gtk_box_remove(GTK_BOX(panel->visualization), child);
        if (mode == 0 || mode == 4) return;
        auto row = gtk_list_box_get_selected_row(GTK_LIST_BOX(panel->sample));
        if (!row) {
            gtk_box_append(GTK_BOX(panel->visualization), label("Select an embedding to explore the sample."));
            return;
        }
        auto anchor = static_cast<size_t>(gtk_list_box_row_get_index(row));
        const auto& sample = panel->inspection.rows.rows;
        if (anchor >= sample.size()) return;
        auto rows = std::make_shared<const std::vector<std::vector<std::string>>>(sample);
        std::shared_ptr<const VectorColorGroups::Grouping> groups;
        if (const auto grouping = panel->colors.fields.find(panel->colorBy); grouping != panel->colors.fields.end())
            groups = std::make_shared<const VectorColorGroups::Grouping>(grouping->second);
        auto computed = std::make_shared<std::optional<VectorLens>>();
        panel->busy(true);
        gtk_box_append(GTK_BOX(panel->visualization), label("Computing sample analysis…"));
        perform({}, [rows, computed, anchor](const auto&, const auto&) {
            Result outcome;
            try { computed->emplace(*rows, anchor); }
            catch (const std::exception& error) { outcome.rows = {{error.what()}}; }
            return outcome;
        }, [panel, rows, computed, mode, anchor, groups](Result outcome) {
            if (!panel->alive()) return;
            panel->busy(false);
            gtk_box_remove(GTK_BOX(panel->visualization), gtk_widget_get_first_child(panel->visualization));
            if (!*computed) {
                gtk_box_append(GTK_BOX(panel->visualization), label(outcome.rows.front().front()));
                return;
            }
            const auto& lens = computed->value();
            const auto& sample = *rows;
            if (mode == 3) {
                auto comparison = label(lens.matrix.empty() ? "Choose a nonzero vector to compare cosine similarity." :
                                                             "Pairwise cosine · choose a cell to compare");
                gtk_label_set_wrap(GTK_LABEL(comparison), true);
                gtk_box_append(GTK_BOX(panel->visualization), comparison);
                auto grid = gtk_grid_new();
                gtk_grid_set_column_spacing(GTK_GRID(grid), 3);
                gtk_grid_set_row_spacing(GTK_GRID(grid), 3);
                for (size_t i = 0; i < lens.matrix.size(); ++i) {
                    auto left = sample[lens.neighbors[i].row][0];
                    auto heading = label(std::to_string(i + 1) + "  " + left);
                    gtk_label_set_max_width_chars(GTK_LABEL(heading), 20);
                    gtk_label_set_ellipsize(GTK_LABEL(heading), PANGO_ELLIPSIZE_END);
                    gtk_grid_attach(GTK_GRID(grid), heading, 0, i + 1, 1, 1);
                    gtk_grid_attach(GTK_GRID(grid), label(std::to_string(i + 1)), i + 1, 0, 1, 1);
                    for (size_t j = 0; j < lens.matrix[i].size(); ++j) {
                        char score[32];
                        g_ascii_formatd(score, sizeof score, "%.3f", lens.matrix[i][j]);
                        auto caption = left + " ↔ " + sample[lens.neighbors[j].row][0] + " · " + score;
                        auto cell = gtk_button_new_with_label(score);
                        gtk_widget_set_tooltip_text(cell, caption.c_str());
                        gtk_accessible_update_property(GTK_ACCESSIBLE(cell), GTK_ACCESSIBLE_PROPERTY_LABEL, caption.c_str(), -1);
                        g_object_set_data_full(G_OBJECT(cell), "comparison", g_strdup(caption.c_str()), g_free);
                        g_signal_connect(cell, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                            auto description = static_cast<const char*>(g_object_get_data(G_OBJECT(button), "comparison"));
                            gtk_label_set_text(GTK_LABEL(data), description);
                        }), comparison);
                        gtk_grid_attach(GTK_GRID(grid), cell, j + 1, i + 1, 1, 1);
                    }
                }
                gtk_box_append(GTK_BOX(panel->visualization), scroller(grid));
                return;
            }
            auto plot = gtk_drawing_area_new();
            gtk_widget_set_vexpand(plot, true);
            gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(plot), 220);
            auto caption = mode == 2 ? "PC1 × PC2 · " + std::to_string(lens.points.size()) + " comparable rows · " +
                std::to_string(static_cast<int>(std::round(lens.variance * 100))) + "% variance" :
                "Cosine similarity · " + sample[anchor][0] + " · nearest 6 in the loaded sample";
            gtk_box_append(GTK_BOX(panel->visualization), label(caption));
            if (groups) {
                auto legend = gtk_flow_box_new();
                gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(legend), GTK_SELECTION_NONE);
                gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(legend), 6);
                for (size_t index = 0; index < groups->values.size(); ++index) {
                    const auto& value = groups->values[index];
                    std::unique_ptr<char, decltype(&g_free)> escaped(g_markup_escape_text(value ? value->c_str() : "Missing", -1), g_free);
                    auto item = label("");
                    const auto markup = std::string("<span foreground=\"") + vectorGroupColor(value.has_value(), index) + "\">●</span> " + escaped.get();
                    gtk_label_set_markup(GTK_LABEL(item), markup.c_str());
                    gtk_label_set_max_width_chars(GTK_LABEL(item), 24);
                    gtk_label_set_ellipsize(GTK_LABEL(item), PANGO_ELLIPSIZE_END);
                    gtk_widget_set_tooltip_text(item, value ? value->c_str() : "Missing");
                    gtk_flow_box_append(GTK_FLOW_BOX(legend), item);
                }
                gtk_box_append(GTK_BOX(panel->visualization), legend);
            }
            struct Plot {
                std::shared_ptr<std::optional<VectorLens>> lens;
                std::shared_ptr<const VectorColorGroups::Grouping> groups;
                std::shared_ptr<const std::vector<std::vector<std::string>>> rows;
                size_t anchor;
                bool atlas;
                double extent = 1e-30;
                GtkWidget *area{}, *viewport{}, *list{}, *summary{}, *clear{};
                double baseWidth = 0, baseHeight = 0;
                bool selecting = false;
                std::optional<std::array<double, 4>> drag;
                std::optional<std::vector<size_t>> selection;

                std::pair<double, double> position(const VectorLens::Point& point, int width, int height) const {
                    const double scale = .42 * std::min(width, height) / extent;
                    return {width / 2.0 + point.x * scale, height / 2.0 - point.y * scale};
                }

                void showSelection() const {
                    std::string text;
                    if (selection) {
                        text = std::to_string(selection->size()) + " embeddings selected";
                        for (size_t i = 0; i < std::min<size_t>(15, selection->size()); ++i) {
                            const auto& title = (*rows)[(*selection)[i]][0];
                            text += "\n" + title;
                        }
                    } else if (selecting) text = "Drag over the map to select embeddings.";
                    gtk_label_set_text(GTK_LABEL(summary), text.c_str());
                    gtk_widget_set_visible(summary, !text.empty());
                    gtk_widget_set_sensitive(clear, selection.has_value());
                    gtk_widget_queue_draw(area);
                }

                void focus(size_t row) const {
                    gtk_list_box_select_row(GTK_LIST_BOX(list), gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), row));
                }
            };
            auto state = new Plot{computed, groups, rows, anchor, mode == 2};
            state->area = plot;
            state->list = panel->sample;
            g_object_set_data_full(G_OBJECT(plot), "vector-plot", state, +[](gpointer data) { delete static_cast<Plot*>(data); });
            if (state->atlas) {
                for (const auto& point : lens.points) state->extent = std::max({state->extent, std::abs(point.x), std::abs(point.y)});
                auto controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
                auto region = gtk_toggle_button_new_with_label("Select region");
                auto clear = gtk_button_new_with_label("Clear selection");
                gtk_widget_set_sensitive(clear, false);
                auto zoom = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 1, 4, .25);
                gtk_widget_set_hexpand(zoom, true);
                gtk_scale_set_draw_value(GTK_SCALE(zoom), true);
                gtk_scale_set_digits(GTK_SCALE(zoom), 2);
                gtk_accessible_update_property(GTK_ACCESSIBLE(zoom), GTK_ACCESSIBLE_PROPERTY_LABEL, "Atlas zoom", -1);
                auto reset = gtk_button_new_with_label("Reset zoom");
                for (auto control : {region, clear, zoom, reset}) gtk_box_append(GTK_BOX(controls), control);
                gtk_box_append(GTK_BOX(panel->visualization), controls);
                auto viewport = scroller(plot);
                gtk_widget_set_size_request(viewport, -1, 160);
                gtk_box_append(GTK_BOX(panel->visualization), viewport);
                auto summary = label("");
                gtk_label_set_selectable(GTK_LABEL(summary), true);
                gtk_label_set_wrap(GTK_LABEL(summary), true);
                auto summaryScroll = gtk_scrolled_window_new();
                gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(summaryScroll), true);
                gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(summaryScroll), 90);
                gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(summaryScroll), summary);
                gtk_box_append(GTK_BOX(panel->visualization), summaryScroll);
                gtk_widget_set_visible(summary, false);
                state->viewport = viewport;
                state->summary = summary;
                state->clear = clear;
                g_signal_connect_object(region, "toggled", G_CALLBACK(+[](GtkToggleButton* button, GtkWidget* area) {
                    auto plot = static_cast<Plot*>(g_object_get_data(G_OBJECT(area), "vector-plot"));
                    plot->selecting = gtk_toggle_button_get_active(button);
                    plot->drag.reset();
                    plot->showSelection();
                }), plot, G_CONNECT_DEFAULT);
                g_signal_connect_object(clear, "clicked", G_CALLBACK(+[](GtkButton*, GtkWidget* area) {
                    auto plot = static_cast<Plot*>(g_object_get_data(G_OBJECT(area), "vector-plot"));
                    plot->selection.reset();
                    plot->showSelection();
                }), plot, G_CONNECT_DEFAULT);
                g_signal_connect_object(reset, "clicked", G_CALLBACK(+[](GtkButton*, GtkRange* zoom) {
                    gtk_range_set_value(zoom, 1);
                }), zoom, G_CONNECT_DEFAULT);
                g_signal_connect_object(zoom, "value-changed", G_CALLBACK(+[](GtkRange* range, GtkWidget* area) {
                    auto plot = static_cast<Plot*>(g_object_get_data(G_OBJECT(area), "vector-plot"));
                    const auto scale = gtk_range_get_value(range);
                    if (plot->baseWidth == 0 || scale == 1) {
                        plot->baseWidth = std::max(240, gtk_widget_get_width(plot->viewport));
                        plot->baseHeight = std::max(160, gtk_widget_get_height(plot->viewport));
                    }
                    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(area), scale == 1 ? 0 : plot->baseWidth * scale);
                    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(area), scale == 1 ? 160 : plot->baseHeight * scale);
                }), plot, G_CONNECT_DEFAULT);
                auto click = gtk_gesture_click_new();
                gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_PRIMARY);
                g_signal_connect(click, "released", G_CALLBACK(+[](GtkGestureClick*, int, double x, double y, gpointer data) {
                    auto plot = static_cast<Plot*>(data);
                    if (plot->selecting) return;
                    const auto width = gtk_widget_get_width(plot->area);
                    const auto height = gtk_widget_get_height(plot->area);
                    std::optional<size_t> nearest;
                    double limit = 9;
                    for (const auto& point : plot->lens->value().points) {
                        const auto position = plot->position(point, width, height);
                        const auto distance = std::hypot(position.first - x, position.second - y);
                        if (distance < limit) { nearest = point.row; limit = distance; }
                    }
                    if (!nearest) return;
                    plot->selection.reset();
                    plot->showSelection();
                    plot->focus(*nearest);
                }), state);
                gtk_widget_add_controller(plot, GTK_EVENT_CONTROLLER(click));
                auto drag = gtk_gesture_drag_new();
                gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(drag), GDK_BUTTON_PRIMARY);
                g_signal_connect(drag, "drag-begin", G_CALLBACK((+[](GtkGestureDrag* gesture, double x, double y, gpointer data) {
                    auto plot = static_cast<Plot*>(data);
                    if (!plot->selecting) {
                        gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_DENIED);
                        return;
                    }
                    plot->drag = std::array{x, y, x, y};
                })), state);
                g_signal_connect(drag, "drag-update", G_CALLBACK(+[](GtkGestureDrag*, double x, double y, gpointer data) {
                    auto plot = static_cast<Plot*>(data);
                    if (!plot->drag) return;
                    (*plot->drag)[2] = (*plot->drag)[0] + x;
                    (*plot->drag)[3] = (*plot->drag)[1] + y;
                    gtk_widget_queue_draw(plot->area);
                }), state);
                g_signal_connect(drag, "drag-end", G_CALLBACK(+[](GtkGestureDrag*, double x, double y, gpointer data) {
                    auto plot = static_cast<Plot*>(data);
                    if (!plot->drag) return;
                    const auto startX = (*plot->drag)[0];
                    const auto startY = (*plot->drag)[1];
                    plot->drag.reset();
                    if (std::hypot(x, y) < 3) { gtk_widget_queue_draw(plot->area); return; }
                    const auto width = gtk_widget_get_width(plot->area);
                    const auto height = gtk_widget_get_height(plot->area);
                    std::vector<size_t> selected;
                    for (const auto& point : plot->lens->value().points) {
                        const auto position = plot->position(point, width, height);
                        if (position.first >= std::min(startX, startX + x) && position.first <= std::max(startX, startX + x) &&
                            position.second >= std::min(startY, startY + y) && position.second <= std::max(startY, startY + y))
                            selected.push_back(point.row);
                    }
                    if (selected.size() == 1) {
                        plot->selection.reset();
                        plot->showSelection();
                        plot->focus(selected.front());
                    } else {
                        plot->selection = std::move(selected);
                        plot->showSelection();
                    }
                }), state);
                gtk_widget_add_controller(plot, GTK_EVENT_CONTROLLER(drag));
            } else {
                gtk_box_append(GTK_BOX(panel->visualization), plot);
            }
            gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(plot), +[](GtkDrawingArea* area, cairo_t* cr, int w, int h, gpointer data) {
                auto& plot = *static_cast<Plot*>(data);
                const auto& lens = plot.lens->value();
                GdkRGBA foreground;
                gtk_widget_get_color(GTK_WIDGET(area), &foreground);
                const double cx = w / 2.0, cy = h / 2.0;
                auto dot = [&](double x, double y, size_t row) {
                    const bool focus = row == plot.anchor;
                    const bool highlighted = plot.selection ? std::ranges::find(*plot.selection, row) != plot.selection->end() : focus;
                    const auto alpha = !plot.selection || highlighted ? 1.0 : .35;
                    if (plot.groups && row < plot.groups->rowGroups.size()) {
                        const auto bucket = plot.groups->rowGroups[row];
                        GdkRGBA color;
                        gdk_rgba_parse(&color, vectorGroupColor(plot.groups->values[bucket].has_value(), bucket));
                        cairo_set_source_rgba(cr, color.red, color.green, color.blue, alpha);
                    } else cairo_set_source_rgba(cr, focus ? .92 : .19, focus ? .49 : .65, focus ? .22 : .64, alpha);
                    cairo_arc(cr, x, y, highlighted ? 6 : 4, 0, 2 * G_PI);
                    if (highlighted) {
                        cairo_fill_preserve(cr);
                        cairo_set_source_rgb(cr, foreground.red, foreground.green, foreground.blue);
                        cairo_set_line_width(cr, 1.5);
                        cairo_stroke(cr);
                    } else cairo_fill(cr);
                };
                cairo_set_source_rgba(cr, foreground.red, foreground.green, foreground.blue, .32);
                if (plot.atlas) {
                    cairo_move_to(cr, 0, cy); cairo_line_to(cr, w, cy);
                    cairo_move_to(cr, cx, 0); cairo_line_to(cr, cx, h); cairo_stroke(cr);
                    for (const auto& point : lens.points) {
                        const auto [x, y] = plot.position(point, w, h);
                        dot(x, y, point.row);
                    }
                    if (plot.drag) {
                        const auto [x, y, endX, endY] = *plot.drag;
                        cairo_rectangle(cr, std::min(x, endX), std::min(y, endY), std::abs(endX - x), std::abs(endY - y));
                        cairo_set_source_rgba(cr, .88, .52, .21, .18);
                        cairo_fill_preserve(cr);
                        cairo_set_source_rgba(cr, .88, .52, .21, .9);
                        cairo_set_line_width(cr, 1);
                        cairo_stroke(cr);
                    }
                } else {
                    const size_t count = lens.neighbors.empty() ? 0 : std::min<size_t>(6, lens.neighbors.size() - 1);
                    for (size_t i = 0; i < count; ++i) {
                        const double angle = 2 * G_PI * i / count;
                        const double x = cx + std::cos(angle) * w * .36, y = cy + std::sin(angle) * h * .36;
                        cairo_set_source_rgba(cr, foreground.red, foreground.green, foreground.blue, .45);
                        cairo_move_to(cr, cx, cy); cairo_line_to(cr, x, y); cairo_stroke(cr);
                        dot(x, y, lens.neighbors[i + 1].row);
                        cairo_set_source_rgb(cr, foreground.red, foreground.green, foreground.blue);
                        cairo_move_to(cr, x + 8, y + 4); cairo_show_text(cr, std::to_string(i + 1).c_str());
                    }
                    dot(cx, cy, plot.anchor);
                }
            }, state, nullptr);
            if (mode == 1 && lens.neighbors.size() < 2)
                gtk_box_append(GTK_BOX(panel->visualization), label("No comparable nonzero neighbors in this sample."));
            if (mode != 1 || lens.neighbors.size() < 2) return;
            for (size_t i = 1; i < std::min<size_t>(7, lens.neighbors.size()); ++i) {
                const auto& neighbor = lens.neighbors[i];
                char score[32];
                g_ascii_formatd(score, sizeof score, "%.3f", neighbor.cosine);
                auto item = gtk_button_new_with_label((std::to_string(i) + "  " + sample[neighbor.row][0] + " · " + score).c_str());
                g_object_set_data(G_OBJECT(item), "sample-row", GUINT_TO_POINTER(neighbor.row));
                g_signal_connect(item, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                    auto list = GTK_LIST_BOX(data);
                    auto index = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button), "sample-row"));
                    gtk_list_box_select_row(list, gtk_list_box_get_row_at_index(list, index));
                }), panel->sample);
                gtk_box_append(GTK_BOX(panel->visualization), item);
            }
        }, {});
    }

    void showVectorMetadata(const std::shared_ptr<VectorPanel>& panel, GtkMenuButton* button) {
        const auto embedding = panel->anchor();
        if (busy || !embedding) return;
        const auto index = static_cast<size_t>(embedding - panel->inspection.rows.rows.data());
        if (index >= panel->colors.metadata.size() || panel->colors.metadata[index].empty()) return;
        const auto& metadata = panel->colors.metadata[index];
        auto root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(root, 10);
        auto heading = label(embedding->front());
        gtk_label_set_wrap(GTK_LABEL(heading), true);
        gtk_widget_add_css_class(heading, "heading");
        gtk_box_append(GTK_BOX(root), heading);
        auto values = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        for (const auto& [key, title] : panel->inspection.labels) {
            const auto field = metadata.find(key);
            if (field == metadata.end()) continue;
            auto name = label(title);
            gtk_widget_add_css_class(name, "dim-label");
            gtk_box_append(GTK_BOX(values), name);
            auto value = label(field->second.displayText());
            gtk_label_set_wrap_mode(GTK_LABEL(value), PANGO_WRAP_WORD_CHAR);
            gtk_label_set_wrap(GTK_LABEL(value), true);
            gtk_label_set_selectable(GTK_LABEL(value), true);
            gtk_box_append(GTK_BOX(values), value);
        }
        auto scroll = scroller(values);
        gtk_widget_set_size_request(scroll, 310, 240);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        gtk_box_append(GTK_BOX(root), scroll);
        auto popover = gtk_popover_new();
        gtk_popover_set_child(GTK_POPOVER(popover), root);
        gtk_menu_button_set_popover(button, popover);
    }

    void loadVectorHealth(const std::shared_ptr<VectorPanel>& panel) {
        const auto columnIndex = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->column));
        if (busy || uri.empty() || columnIndex >= panel->columns.size()) return;
        const auto column = panel->columns[columnIndex];
        if (!column.canExplore()) return;
        const auto space = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->scope));
        const bool selected = space > 0 && space <= panel->inspection.scopes.rows.size();
        const auto key = selected ? panel->inspection.scopes.rows[space - 1][0] : std::string{};
        auto scopeLabel = selected ? panel->inspection.scopes.rows[space - 1][1] : "All spaces";
        if (scopeLabel.empty()) scopeLabel = "Unlabeled space";
        auto report = std::make_shared<VectorColumnHealth>();
        panel->busy(true);
        gtk_label_set_text(GTK_LABEL(panel->notice), "Reading column health…");
        perform(uri, [report, key, column](const auto& address, const auto& credential) {
            Result outcome;
            try { *report = Database(address, credential).vectorHealth(column, key); }
            catch (const std::exception& error) { outcome.rows = {{error.what()}}; }
            return outcome;
        }, [this, panel, report, column, scopeLabel](Result outcome) {
            if (!panel->alive()) return;
            panel->busy(false);
            if (!outcome.rows.empty()) {
                gtk_label_set_text(GTK_LABEL(panel->notice), outcome.rows.front().front().c_str());
                return;
            }
            gtk_label_set_text(GTK_LABEL(panel->notice), "Column health snapshot ready.");
            showVectorHealth(panel, column, scopeLabel, *report);
        }, password);
    }

    void showVectorHealth(const std::shared_ptr<VectorPanel>& panel, const VectorColumnInfo& column,
                          const std::string& scope, const VectorColumnHealth& report) {
        auto parent = static_cast<GtkWindow*>(g_weak_ref_get(&panel->window));
        if (!parent) return;
        auto modal = GTK_WINDOW(queryWindow("Column health", 640, report.spaces.size() > 1 ? 465 : 260));
        gtk_window_set_transient_for(modal, parent);
        g_object_unref(parent);
        auto root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 9);
        pad(root, 16);
        gtk_window_set_child(modal, root);
        auto heading = label("Column health");
        gtk_widget_add_css_class(heading, "title-2");
        gtk_box_append(GTK_BOX(root), heading);
        gtk_box_append(GTK_BOX(root), label(column.label() + " · Read-only snapshot"));
        auto facts = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 15);
        gtk_box_set_homogeneous(GTK_BOX(facts), true);
        auto fact = [&](const std::string& name, const std::string& value) {
            auto tile = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
            gtk_box_append(GTK_BOX(tile), label(name));
            auto metric = label(value);
            gtk_widget_add_css_class(metric, "heading");
            gtk_box_append(GTK_BOX(tile), metric);
            gtk_box_append(GTK_BOX(facts), tile);
        };
        auto decimal = [](double value, const char* format) {
            char buffer[G_ASCII_DTOSTR_BUF_SIZE];
            return std::string(g_ascii_formatd(buffer, sizeof buffer, format, value));
        };
        const auto counts = report.linked ? report.linked->counts : report.totals;
        fact("Coverage", counts.rows ? decimal(100.0 * counts.embedded / counts.rows, "%.1f") + "%" : "—");
        fact("Missing", std::to_string(counts.missing()));
        fact("Zero vectors", report.sampleCount ? std::to_string(report.zeroCount) : "—");
        fact("Norm range", report.norms ? decimal(report.norms->first, "%.3f") + "–" + decimal(report.norms->second, "%.3f") : "—");
        gtk_box_append(GTK_BOX(root), facts);
        if (report.linked) {
            auto context = label(std::to_string(counts.embedded) + " of " + std::to_string(counts.rows) + " rows in " +
                report.linked->relation + " have an embedding in " + scope + ". Each linked record counts once.");
            gtk_label_set_wrap(GTK_LABEL(context), true);
            gtk_box_append(GTK_BOX(root), context);
        }
        gtk_box_append(GTK_BOX(root), label("Whole column · " + std::to_string(report.totals.rows) + " rows · " +
            std::to_string(report.totals.embedded) + " embedded · " + std::to_string(report.totals.missing()) + " missing"));
        auto sample = scope + " · " + std::to_string(report.sampleCount) + " vectors sampled (up to 500)";
        for (const auto& [dimensions, count] : report.dimensions)
            sample += " · " + std::to_string(dimensions) + "D: " + std::to_string(count);
        auto sampleLabel = label(sample);
        gtk_label_set_wrap(GTK_LABEL(sampleLabel), true);
        gtk_box_append(GTK_BOX(root), sampleLabel);
        if (report.spaces.size() > 1) {
            gtk_box_append(GTK_BOX(root), label("Embedding sets"));
            auto spaces = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
            for (const auto& space : report.spaces) {
                auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
                auto summary = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
                gtk_widget_set_hexpand(summary, true);
                gtk_box_append(GTK_BOX(summary), label(space.label));
                gtk_box_append(GTK_BOX(summary), label(std::to_string(space.counts.rows) + " rows · " + std::to_string(space.counts.embedded) + " embedded · " +
                    std::to_string(space.counts.missing()) + " missing"));
                auto bar = gtk_progress_bar_new();
                gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(bar), static_cast<double>(space.counts.rows) / report.spaces.front().counts.rows);
                gtk_box_append(GTK_BOX(summary), bar);
                gtk_box_append(GTK_BOX(row), summary);
                auto explore = actionButton(row, "Explore", [this, panel, modal, key = space.key] {
                    gtk_window_destroy(modal);
                    gtk_editable_set_text(GTK_EDITABLE(panel->search), "");
                    inspectVectors(panel, {}, key);
                });
                gtk_widget_set_valign(explore, GTK_ALIGN_CENTER);
                gtk_widget_set_sensitive(explore, space.counts.embedded > 0);
                gtk_box_append(GTK_BOX(spaces), row);
            }
            gtk_box_append(GTK_BOX(root), scroller(spaces));
        }
        auto close = actionButton(root, "Close", [modal] { gtk_window_destroy(modal); });
        gtk_widget_set_halign(close, GTK_ALIGN_END);
        gtk_window_present(modal);
    }

    void inspectVectors(const std::shared_ptr<VectorPanel>& panel, std::optional<VectorInvestigation> restore = {},
                        std::optional<std::string> requestedScope = {}) {
        const auto columnIndex = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->column));
        if (busy || columnIndex >= panel->columns.size() || !panel->columns[columnIndex].canExplore()) return;
        auto column = panel->columns[columnIndex];
        auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->scope));
        auto scope = requestedScope ? *requestedScope : restore ? restore->scope :
            index > 0 && index <= panel->inspection.scopes.rows.size() ? panel->inspection.scopes.rows[index - 1][0] : "";
        const auto choice = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->labels));
        const auto labelChoice = choice > 0 && choice <= panel->inspection.labels.size() ? panel->inspection.labels[choice - 1].first : std::string{};
        std::string search = gtk_editable_get_text(GTK_EDITABLE(panel->search));
        auto inspected = std::make_shared<VectorInspection>();
        panel->busy(true);
        gtk_label_set_text(GTK_LABEL(panel->notice), "Reading vector coverage and sample…");
        perform(uri, [column, scope, search, inspected, restore, labelChoice](const auto& address, const auto& credential) {
            Result outcome;
            try { *inspected = Database(address, credential).vectorInspect(column, scope, search, restore ? &*restore : nullptr, labelChoice); }
            catch (const std::exception& error) { outcome.rows = {{error.what()}}; }
            return outcome;
        }, [this, panel, inspected, restore](Result result) {
            if (!panel->alive()) return;
            panel->clear();
            if (!result.rows.empty()) {
                gtk_label_set_text(GTK_LABEL(panel->notice), result.rows.front().front().c_str());
                panel->busy(false);
                return;
            }
            panel->inspection = std::move(*inspected);
            if (panel->inspection.ranked && restore) panel->rankedSearch = restore->rankedSearch;
            panel->sampleLoaded = true;
            panel->changing = true;
            auto names = gtk_string_list_new(nullptr);
            gtk_string_list_append(names, "All spaces");
            guint index = 0, position = 0;
            for (const auto& entry : panel->inspection.scopes.rows) {
                gtk_string_list_append(names, entry[1].empty() ? "Unlabeled space" : entry[1].c_str());
                ++position;
                if (entry[0] == panel->inspection.appliedScope) index = position;
            }
            gtk_drop_down_set_model(GTK_DROP_DOWN(panel->scope), G_LIST_MODEL(names));
            gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->scope), index);
            g_object_unref(names);
            auto labels = gtk_string_list_new(nullptr);
            gtk_string_list_append(labels, "Automatic labels");
            guint appliedLabel = 0;
            for (guint index = 0; index < panel->inspection.labels.size(); ++index) {
                const auto& [key, title] = panel->inspection.labels[index];
                gtk_string_list_append(labels, title.c_str());
                if (key == panel->inspection.appliedLabel) appliedLabel = index + 1;
            }
            gtk_drop_down_set_model(GTK_DROP_DOWN(panel->labels), G_LIST_MODEL(labels));
            gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->labels), appliedLabel);
            g_object_unref(labels);
            auto focus = populateVectorSample(*panel);
            panel->changing = false;
            if (panel->inspection.ranked) {
                gtk_label_set_text(GTK_LABEL(panel->sampleHeading), "Exact neighbors");
                if (!focus) focus = gtk_list_box_get_row_at_index(GTK_LIST_BOX(panel->sample), 0);
            }
            if (!panel->inspection.coverage.rows.empty()) {
                auto counts = panel->inspection.coverage.rows.front();
                gtk_label_set_text(GTK_LABEL(panel->coverage),
                    (counts[1] + " of " + counts[0] + " embedded · " + counts[2] + " missing").c_str());
            }
            if (!panel->inspection.notice.empty()) gtk_label_set_text(GTK_LABEL(panel->notice), panel->inspection.notice.c_str());
            else if (restore) gtk_label_set_text(GTK_LABEL(panel->notice), ("Restored " + restore->name + ".").c_str());
            else gtk_label_set_text(GTK_LABEL(panel->notice), panel->inspection.rows.truncated ?
                "Sample limited to 500 rows. Select an anchor to find neighbors in its space." :
                "Select an anchor to find neighbors in its space.");
            panel->busy(false);
            if (focus) gtk_list_box_select_row(GTK_LIST_BOX(panel->sample), focus);
            if (focus && restore && !restore->rankedSearch && restore->restoreNeighbors && panel->inspection.notice.empty())
                findVectorNeighbors(panel);
            scheduleVectorInvestigation(panel);
        }, password);
    }

    static GtkListBoxRow* applyVectorDimension(VectorPanel& panel, guint group) {
        const auto& rows = panel.dimensions[group].rows;
        gtk_list_box_invalidate_filter(GTK_LIST_BOX(panel.sample));
        if (!panel.inspection.ranked) {
            const auto heading = "Embeddings · " + std::to_string(rows.size()) + " of " +
                std::to_string(panel.inspection.rows.rows.size()) + " sampled";
            gtk_label_set_text(GTK_LABEL(panel.sampleHeading), heading.c_str());
        }
        return gtk_list_box_get_row_at_index(GTK_LIST_BOX(panel.sample), rows.front());
    }

    static GtkListBoxRow* populateVectorSample(VectorPanel& panel) {
        panel.colors = VectorColorGroups(panel.inspection.rows.rows);
        auto names = gtk_string_list_new(nullptr);
        gtk_string_list_append(names, "Single color");
        guint appliedColor = 0;
        for (const auto& [key, title] : panel.inspection.labels) {
            if (!panel.colors.fields.contains(key)) continue;
            panel.colorKeys.push_back(key);
            gtk_string_list_append(names, title.c_str());
            if (key == panel.colorBy) appliedColor = panel.colorKeys.size();
        }
        if (appliedColor == 0) panel.colorBy.clear();
        gtk_drop_down_set_model(GTK_DROP_DOWN(panel.colorPicker), G_LIST_MODEL(names));
        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel.colorPicker), appliedColor);
        g_object_unref(names);
        const auto mode = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel.display));
        gtk_widget_set_visible(panel.colorPicker, (mode == 1 || mode == 2) && !panel.colorKeys.empty());
        GtkListBoxRow* focus = nullptr;
        for (size_t i = 0; i < panel.inspection.rows.rows.size(); ++i) {
            const auto& row = panel.inspection.rows.rows[i];
            auto heading = panel.inspection.ranked ? std::to_string(i + 1) + ". " + row[0] + " · Distance " + row[6] : row[0];
            auto item = label(heading + "\n" + row[1]);
            gtk_label_set_ellipsize(GTK_LABEL(item), PANGO_ELLIPSIZE_END);
            pad(item, 6);
            gtk_list_box_append(GTK_LIST_BOX(panel.sample), item);
            if (row[3] == panel.inspection.restoredFocus) focus = gtk_list_box_get_row_at_index(GTK_LIST_BOX(panel.sample), i);
            if (row[3] == panel.inspection.restoredPin) panel.pinnedRow = i;
        }
        panel.dimensions = VectorLens::dimensions(panel.inspection.rows.rows);
        if (panel.dimensions.size() > 1) {
            auto sizes = gtk_string_list_new(nullptr);
            guint selected = 0;
            for (guint index = 0; index < panel.dimensions.size(); ++index) {
                const auto& group = panel.dimensions[index];
                const auto title = std::to_string(group.size) + "D · " + std::to_string(group.rows.size()) + " rows";
                gtk_string_list_append(sizes, title.c_str());
                if (focus && std::ranges::binary_search(group.rows, static_cast<size_t>(gtk_list_box_row_get_index(focus))))
                    selected = index;
            }
            gtk_drop_down_set_model(GTK_DROP_DOWN(panel.dimensionPicker), G_LIST_MODEL(sizes));
            g_object_unref(sizes);
            gtk_drop_down_set_selected(GTK_DROP_DOWN(panel.dimensionPicker), selected);
            gtk_widget_set_visible(panel.dimensionPicker, true);
            auto first = applyVectorDimension(panel, selected);
            if (!focus) focus = first;
        }
        return focus;
    }

    void exploreVectorNeighbors(const std::shared_ptr<VectorPanel>& panel, guint destination = 2) {
        if (busy || panel->working || panel->rankedNeighbors.rows.empty()) return;
        auto ranked = Database::vectorNeighborSample(panel->rankedNeighbors);
        const std::string coverage = gtk_label_get_text(GTK_LABEL(panel->coverage));
        auto search = std::move(panel->neighborSearch);
        panel->clear();
        panel->sampleLoaded = true;
        panel->inspection.rows = std::move(ranked);
        panel->inspection.ranked = true;
        panel->rankedSearch = std::move(search);
        panel->inspection.restoredFocus.clear();
        panel->inspection.restoredPin.clear();
        panel->changing = true;
        populateVectorSample(*panel);
        panel->changing = false;
        gtk_label_set_text(GTK_LABEL(panel->sampleHeading), "Exact neighbors");
        gtk_label_set_text(GTK_LABEL(panel->coverage), coverage.c_str());
        gtk_label_set_text(GTK_LABEL(panel->notice),
            ("Exploring " + std::to_string(panel->inspection.rows.rows.size()) + " exact neighbors ranked by distance.").c_str());
        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->display), destination);
        gtk_list_box_select_row(GTK_LIST_BOX(panel->sample), gtk_list_box_get_row_at_index(GTK_LIST_BOX(panel->sample), 0));
    }

    std::optional<VectorInvestigation> captureVectorInvestigation(const VectorPanel& panel, const std::string& name) const {
        auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel.column));
        if (!panel.sampleLoaded || index >= panel.columns.size()) return {};
        const auto& column = panel.columns[index];
        auto bookmark = [&](const std::vector<std::string>* row) -> std::optional<VectorBookmark> {
            if (!row || panel.inspection.primaryKey.empty() || (*row)[3] == "NULL") return {};
            return VectorBookmark{panel.inspection.primaryKey, (*row)[3]};
        };
        const auto pin = panel.pinnedRow && *panel.pinnedRow < panel.inspection.rows.rows.size() ?
            &panel.inspection.rows.rows[*panel.pinnedRow] : nullptr;
        return VectorInvestigation{"", name, column.schema, column.table, column.column, panel.inspection.appliedScope,
            gtk_editable_get_text(GTK_EDITABLE(panel.search)), static_cast<int>(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel.display))),
            static_cast<int>(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel.metric))), bookmark(panel.anchor()), bookmark(pin),
            !panel.rankedSearch && gtk_drop_down_get_selected(GTK_DROP_DOWN(panel.display)) == 0 &&
                panel.neighborsLoaded && !panel.hasPastedVector(),
            panel.inspection.appliedLabel, panel.colorBy, panel.rankedSearch};
    }

    void scheduleVectorInvestigation(const std::shared_ptr<VectorPanel>& panel) {
        if (panel->profileID.empty() || !panel->investigationsWritable) return;
        if (panel->investigationTimer) g_source_remove(panel->investigationTimer);
        using BookmarkOwner = std::weak_ptr<VectorPanel>;
        panel->investigationTimer = g_timeout_add_full(G_PRIORITY_DEFAULT, 300, +[](gpointer data) -> gboolean {
            if (auto panel = static_cast<BookmarkOwner*>(data)->lock()) {
                panel->investigationTimer = 0;
                if (!panel->working && panel->alive()) panel->owner->rememberVectorInvestigation(panel);
            }
            return G_SOURCE_REMOVE;
        }, new BookmarkOwner(panel), +[](gpointer data) { delete static_cast<BookmarkOwner*>(data); });
    }

    void rememberVectorInvestigation(const std::shared_ptr<VectorPanel>& panel) {
        if (panel->profileID.empty() || !panel->investigationsWritable) return;
        auto view = captureVectorInvestigation(*panel, "Last investigation");
        if (!view) return;
        if (panel->investigations.last) {
            view->id = panel->investigations.last->id;
            view->name = panel->investigations.last->name;
            if (*view == *panel->investigations.last) return;
        }
        try {
            auto next = store.vectorInvestigations(panel->profileID);
            next.last = std::move(view);
            store.saveVectorInvestigations(panel->profileID, next);
            panel->investigations = std::move(next);
        }
        catch (const std::exception& error) {
            gtk_label_set_text(GTK_LABEL(status), ("Could not remember the Vector Lab view. " + std::string(error.what())).c_str());
        }
    }

    void showSavedInvestigations(const std::shared_ptr<VectorPanel>& panel) {
        const auto allowed = !panel->profileID.empty() && panel->investigationsWritable && panel->sampleLoaded && !panel->working;
        gtk_widget_set_sensitive(panel->saveInvestigation, allowed);
        gtk_widget_set_sensitive(panel->investigationName, allowed);
        if (allowed) {
            auto anchor = panel->anchor();
            const auto& column = panel->columns.at(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->column)));
            auto search = std::string(gtk_editable_get_text(GTK_EDITABLE(panel->search)));
            auto name = column.table + " · " + (search.empty() ? (anchor ? (*anchor)[0] : "Sample") : search);
            gtk_editable_set_text(GTK_EDITABLE(panel->investigationName), name.c_str());
        }
        panel->clearOutput(panel->savedInvestigations);
        if (panel->profileID.empty()) {
            gtk_box_append(GTK_BOX(panel->savedInvestigations), label("Save this connection as a profile to keep investigations."));
        } else if (panel->investigations.saved.empty()) {
            gtk_box_append(GTK_BOX(panel->savedInvestigations), label("No saved investigations"));
        }
        struct OpenSaved { std::weak_ptr<VectorPanel> panel; VectorInvestigation view; };
        for (const auto& view : panel->investigations.saved) {
            auto button = gtk_button_new_with_label(view.name.c_str());
            auto command = new OpenSaved {panel, view};
            g_signal_connect_data(button, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
                auto& command = *static_cast<OpenSaved*>(data);
                if (auto panel = command.panel.lock()) {
                    auto view = command.view;
                    gtk_menu_button_popdown(GTK_MENU_BUTTON(panel->investigationMenu));
                    panel->owner->openVectorInvestigation(panel, view);
                }
            }), command, +[](gpointer data, GClosure*) { delete static_cast<OpenSaved*>(data); }, G_CONNECT_DEFAULT);
            gtk_box_append(GTK_BOX(panel->savedInvestigations), button);
        }
    }

    void saveVectorInvestigation(const std::shared_ptr<VectorPanel>& panel) {
        if (panel->working || panel->profileID.empty() || !panel->investigationsWritable) return;
        std::unique_ptr<char, decltype(&g_free)> name(g_strdup(gtk_editable_get_text(GTK_EDITABLE(panel->investigationName))), g_free);
        auto view = captureVectorInvestigation(*panel, g_strstrip(name.get()));
        if (!view) return;
        if (view->name.empty()) {
            gtk_label_set_text(GTK_LABEL(panel->notice), "Enter a name for the investigation.");
            return;
        }
        try {
            auto next = store.vectorInvestigations(panel->profileID);
            auto old = std::find_if(next.saved.begin(), next.saved.end(), [&](const auto& saved) {
                return saved.name == view->name && saved.schema == view->schema && saved.table == view->table && saved.column == view->column;
            });
            if (old != next.saved.end()) {
                view->id = old->id;
                next.saved.erase(old);
            } else {
                std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free);
                view->id = id.get();
            }
            next.saved.insert(next.saved.begin(), *view);
            next.last = *view;
            store.saveVectorInvestigations(panel->profileID, next);
            panel->investigations = std::move(next);
            gtk_menu_button_popdown(GTK_MENU_BUTTON(panel->investigationMenu));
            gtk_label_set_text(GTK_LABEL(panel->notice), panel->inspection.ranked && !view->rankedSearch ?
                "Investigation saved. Restoring ranked results requires a seed row with a readable primary key." :
                ((panel->anchor() && !view->focus) || (panel->pinnedRow && !view->pin)) ?
                    "Investigation saved. Restoring selected rows requires a readable primary key." : "Investigation saved locally.");
        } catch (const std::exception& error) { gtk_label_set_text(GTK_LABEL(panel->notice), error.what()); }
    }

    void openVectorInvestigation(const std::shared_ptr<VectorPanel>& panel, const VectorInvestigation& view) {
        if (busy || panel->working) return;
        auto source = std::find_if(panel->columns.begin(), panel->columns.end(), [&](const auto& column) {
            return column.schema == view.schema && column.table == view.table && column.column == view.column;
        });
        if (source == panel->columns.end()) {
            gtk_label_set_text(GTK_LABEL(panel->notice), "The saved vector column is unavailable.");
            return;
        }
        panel->clear();
        panel->changing = true;
        panel->colorBy = view.colorBy;
        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->column), source - panel->columns.begin());
        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->metric), std::clamp(view.metric, 0, 2));
        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->display), std::clamp(view.display, 0, 4));
        gtk_editable_set_text(GTK_EDITABLE(panel->search), view.filter.c_str());
        panel->changing = false;
        inspectVectors(panel, view);
    }

    void findVectorNeighbors(const std::shared_ptr<VectorPanel>& panel, std::optional<guint> destination = {}) {
        if (busy || panel->working || !panel->sampleLoaded) return;
        auto seed = destination ? "" : editorContents(panel->pastedVector);
        const auto pasted = seed.find_first_not_of(" \t\r\n") != std::string::npos;
        const auto row = panel->anchor();
        if (!pasted && !row) return;
        if (!pasted) seed = (*row)[1];
        const auto scope = pasted ? panel->inspection.appliedScope : (*row)[2];
        const auto anchor = pasted ? "pasted vector" : (*row)[0];
        auto column = panel->columns.at(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->column)));
        auto metric = static_cast<VectorMetric>(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->metric)));
        std::string search = pasted ? "" : gtk_editable_get_text(GTK_EDITABLE(panel->search));
        std::optional<VectorRankedSearch> bookmark;
        if (!pasted && !panel->inspection.primaryKey.empty() && (*row)[3] != "NULL") {
            bookmark = VectorRankedSearch{VectorBookmark{panel->inspection.primaryKey, (*row)[3]},
                scope, search, static_cast<int>(metric)};
        }
        panel->busy(true);
        gtk_label_set_text(GTK_LABEL(panel->notice), "Searching PostgreSQL…");
        perform(uri, [column, scope, seed = std::move(seed), metric, search, label = panel->inspection.appliedLabel](const auto& address, const auto& credential) {
            try { return Database(address, credential).vectorNeighbors(column, scope, search, seed, metric, label); }
            catch (const std::exception& error) {
                Result outcome;
                outcome.rows = {{error.what()}};
                return outcome;
            }
        }, [this, panel, anchor, destination, bookmark = std::move(bookmark)](Result result) {
            if (!panel->alive()) return;
            panel->clearNeighbors();
            if (result.columns.empty() && !result.rows.empty()) {
                gtk_label_set_text(GTK_LABEL(panel->notice), result.rows.front().front().c_str());
            } else {
                panel->neighborsLoaded = true;
                for (const auto& row : result.rows)
                    gtk_box_append(GTK_BOX(panel->neighbors), label(row[0] + " · " + row[1]));
                panel->rankedNeighbors = std::move(result);
                panel->neighborSearch = bookmark;
                gtk_label_set_text(GTK_LABEL(panel->notice),
                    (std::to_string(panel->rankedNeighbors.rows.size()) + " results · anchor " + anchor).c_str());
            }
            panel->busy(false);
            if (destination && !panel->rankedNeighbors.rows.empty()) exploreVectorNeighbors(panel, *destination);
            scheduleVectorInvestigation(panel);
        }, password);
    }

    void checkVectorQuality(const std::shared_ptr<VectorPanel>& panel) {
        auto anchor = panel->anchor();
        if (busy || !anchor || (*anchor)[3] == "NULL") return;
        auto column = panel->columns.at(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->column)));
        auto metric = static_cast<VectorMetric>(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->metric)));
        std::string filter = gtk_editable_get_text(GTK_EDITABLE(panel->search));
        auto measured = std::make_shared<VectorSearchQuality>();
        panel->busy(true);
        panel->clearOutput(panel->qualityOutput);
        gtk_label_set_text(GTK_LABEL(panel->notice), "Comparing PostgreSQL search plans…");
        perform(uri, [column, row = *anchor, metric, filter, measured, label = panel->inspection.appliedLabel](const auto& address, const auto& credential) {
            Result outcome;
            try { *measured = Database(address, credential).vectorSearchQuality(column, row, filter, metric, label); }
            catch (const std::exception& error) { outcome.rows = {{error.what()}}; }
            return outcome;
        }, [panel, measured](Result outcome) {
            if (!panel->alive()) return;
            panel->busy(false);
            if (!outcome.rows.empty()) {
                gtk_label_set_text(GTK_LABEL(panel->notice), outcome.rows.front().front().c_str());
                return;
            }
            auto output = GTK_BOX(panel->qualityOutput);
            auto line = [output](const std::string& message) {
                auto text = label(message);
                gtk_label_set_wrap(GTK_LABEL(text), true);
                gtk_label_set_selectable(GTK_LABEL(text), true);
                gtk_box_append(output, text);
            };
            const auto& report = *measured;
            auto rows = report.exact.rows.size();
            if (!report.planned.approximate) line("PostgreSQL chose an exact search plan.");
            else if (!rows) line("The exact baseline returned no neighbors.");
            else line(std::to_string(report.shared) + " of " + std::to_string(rows) + " exact neighbors returned · " +
                ResultChart::numeric(100.0 * report.shared / rows) + "% overlap");
            line("Planned " + ResultChart::numeric(report.planned.milliseconds) + " ms · " + std::to_string(report.planned.rows.size()) + " rows");
            line("Exact " + ResultChart::numeric(report.exact.milliseconds) + " ms · " + std::to_string(rows) + " rows");
            for (const auto& [schema, name] : report.planned.indexes) line("Index · " + (schema.empty() ? name : schema + "." + name));
            line("One read-only snapshot. Both searches use the selected space and current label filter. Timings can vary, and ties can change the top 25.");
            std::set<std::string> found;
            for (const auto& row : report.planned.rows) found.insert(row[3]);
            for (const auto& row : report.exact.rows) if (!found.contains(row[3])) line("Missed · " + row[0] + " · " + row[1]);
            auto expander = gtk_expander_new("Query plans");
            auto plans = label("PLANNED\n" + report.planned.plan + "\n\nEXACT\n" + report.exact.plan);
            gtk_label_set_selectable(GTK_LABEL(plans), true);
            gtk_label_set_wrap(GTK_LABEL(plans), true);
            gtk_label_set_wrap_mode(GTK_LABEL(plans), PANGO_WRAP_WORD_CHAR);
            gtk_widget_add_css_class(plans, "monospace");
            gtk_expander_set_child(GTK_EXPANDER(expander), plans);
            gtk_box_append(output, expander);
            gtk_label_set_text(GTK_LABEL(panel->notice), "Search quality measured in a read-only snapshot.");
        }, password);
    }

    void loadVectorCounterparts(const std::shared_ptr<VectorPanel>& panel) {
        auto anchor = panel->anchor();
        auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->targetSpace));
        if (busy || !anchor || index == 0 || index > panel->otherSpaces.size()) return;
        auto column = panel->columns.at(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->column)));
        auto target = panel->otherSpaces[index - 1];
        panel->busy(true);
        panel->setCandidates();
        gtk_label_set_text(GTK_LABEL(panel->notice), "Looking for the same record in the selected space…");
        perform(uri, [column, target, key = (*anchor)[4], label = panel->inspection.appliedLabel](const auto& address, const auto& credential) {
            try { return Database(address, credential).vectorCounterparts(column, key, target, label); }
            catch (const std::exception& error) {
                Result outcome;
                outcome.rows = {{error.what()}};
                return outcome;
            }
        }, [this, panel, target](Result result) {
            if (!panel->alive()) return;
            panel->busy(false);
            if (result.columns.empty()) {
                gtk_label_set_text(GTK_LABEL(panel->notice), result.rows.front().front().c_str());
                return;
            }
            auto message = result.rows.empty() ? "This record has no embedding in the selected space." :
                std::to_string(result.rows.size()) + " matching embeddings" + (result.truncated ? " · preview limited" : ".");
            panel->setCandidates(std::move(result));
            if (panel->candidates.rows.empty()) {
                actionButton(panel->pipelineOutput, "Explore other space", [this, panel, target] {
                    if (busy || panel->working) return;
                    gtk_editable_set_text(GTK_EDITABLE(panel->search), "");
                    gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->display), 0);
                    inspectVectors(panel, {}, target);
                });
            }
            gtk_label_set_text(GTK_LABEL(panel->notice), message.c_str());
        }, password);
    }

    void compareVectorPipelines(const std::shared_ptr<VectorPanel>& panel) {
        auto anchor = panel->anchor();
        auto row = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->counterpart));
        if (busy || !anchor || row >= panel->candidates.rows.size()) return;
        auto column = panel->columns.at(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->column)));
        auto metric = static_cast<VectorMetric>(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->metric)));
        auto ranks = std::make_shared<std::vector<VectorRankChange>>();
        panel->busy(true);
        panel->clearOutput(panel->pipelineOutput);
        gtk_label_set_text(GTK_LABEL(panel->notice), "Comparing nearest records across embedding spaces…");
        perform(uri, [column, left = *anchor, right = panel->candidates.rows[row], metric, ranks, label = panel->inspection.appliedLabel](const auto& address, const auto& credential) {
            Result outcome;
            try { *ranks = Database(address, credential).vectorComparePipelines(column, left, right, metric, label); }
            catch (const std::exception& error) { outcome.rows = {{error.what()}}; }
            return outcome;
        }, [panel, ranks](Result outcome) {
            if (!panel->alive()) return;
            panel->busy(false);
            if (!outcome.rows.empty()) {
                gtk_label_set_text(GTK_LABEL(panel->notice), outcome.rows.front().front().c_str());
                return;
            }
            auto output = GTK_BOX(panel->pipelineOutput);
            auto leftOnly = std::count_if(ranks->begin(), ranks->end(), [](const auto& item) { return item.right == 0; });
            auto rightOnly = std::count_if(ranks->begin(), ranks->end(), [](const auto& item) { return item.left == 0; });
            gtk_box_append(output, label(std::to_string(ranks->size() - leftOnly - rightOnly) + " shared · " +
                std::to_string(leftOnly) + " left only · " + std::to_string(rightOnly) + " right only"));
            auto note = label("Up to 25 embedding rows per space, grouped by underlying record. The anchor record is excluded.");
            gtk_label_set_wrap(GTK_LABEL(note), true);
            gtk_box_append(output, note);
            auto grid = gtk_grid_new();
            gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
            gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
            const char* headings[] = {"Record", "Left", "Right"};
            for (int i = 0; i < 3; ++i) gtk_grid_attach(GTK_GRID(grid), label(headings[i]), i, 0, 1, 1);
            for (size_t i = 0; i < ranks->size(); ++i) {
                const auto& item = (*ranks)[i];
                gtk_grid_attach(GTK_GRID(grid), label(item.label), 0, i + 1, 1, 1);
                gtk_grid_attach(GTK_GRID(grid), label(item.left ? std::to_string(item.left) : "—"), 1, i + 1, 1, 1);
                gtk_grid_attach(GTK_GRID(grid), label(item.right ? std::to_string(item.right) : "—"), 2, i + 1, 1, 1);
            }
            gtk_box_append(output, grid);
            gtk_label_set_text(GTK_LABEL(panel->notice), "Pipeline comparison measured in a read-only snapshot.");
        }, password);
    }

    static const char* extensionActionName(ExtensionAction action) {
        if (action == ExtensionAction::install) return "Install";
        if (action == ExtensionAction::update) return "Update";
        return "Remove";
    }

    struct ExtensionPanel {
        Workspace* owner;
        GtkWidget *window, *picker, *details, *editable, *search, *category, *filter, *docs, *summary, *notice, *reload;
        std::vector<ExtensionInfo> items;
        std::vector<ExtensionGuide::Row> guide;
        std::vector<size_t> matches;
        bool online = false;
        bool loading = false;
        std::array<GtkWidget*, 3> actions{};
        GtkWidget* insight{};
        GtkWidget* footprint{};
        static constexpr std::array<ExtensionAction, 3> verbs = {
            ExtensionAction::install, ExtensionAction::update, ExtensionAction::remove};

        const ExtensionGuide::Row* chosen() const {
            size_t index = gtk_drop_down_get_selected(GTK_DROP_DOWN(picker));
            return index < matches.size() ? &guide[matches[index]] : nullptr;
        }
        const ExtensionInfo* selected() const { const auto row = chosen(); return row ? &row->server : nullptr; }

        ExtensionGuide::Status filterStatus() const {
            const auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(filter));
            if (index == GTK_INVALID_LIST_POSITION) return ExtensionGuide::Status::all;
            return !online && index == 1 ? ExtensionGuide::Status::visual :
                static_cast<ExtensionGuide::Status>(std::min(index, 4u));
        }

        void refresh() {
            const auto* row = chosen();
            const auto* item = selected();
            std::string detail = "No extensions match these filters.";
            if (row) {
                detail = row->title() + "\n" + item->name + " · " + row->category() + "\n\n" + row->summary();
                if (row->guide && row->guide->preload) detail += "\nRequires server preload";
                if (online) detail += "\n\nInstalled " + (item->installed.empty() ? "—" : item->installed) +
                    "  ·  Available " + (item->available.empty() ? "—" : item->available);
                if (!item->schema.empty()) detail += "\nSchema " + item->schema;
                if (!item->requiresExtensions.empty()) {
                    detail += "\nDependencies";
                    for (const auto& extension : item->requiresExtensions) detail += " · " + extension;
                }
            }
            gtk_label_set_text(GTK_LABEL(details), detail.c_str());
            const bool hasDocs = row && row->guide && !row->guide->docs.empty();
            if (hasDocs) gtk_link_button_set_uri(GTK_LINK_BUTTON(docs), row->guide->docs.c_str());
            gtk_widget_set_visible(docs, hasDocs);
            bool allowed = online && !loading && owner->pending.empty() && gtk_check_button_get_active(GTK_CHECK_BUTTON(editable));
            gtk_widget_set_visible(editable, online);
            gtk_widget_set_sensitive(editable, !loading && owner->pending.empty());
            gtk_widget_set_sensitive(reload, !loading && !owner->uri.empty());
            gtk_widget_set_visible(insight, false);
            gtk_widget_set_visible(footprint, online && row && row->installed());
            gtk_widget_set_sensitive(footprint, !loading && !owner->busy);
            if (online && item && !item->installed.empty()) {
                const bool vector = item->name == "vector" || item->name == "vectorscale";
                auto page = ExtensionInsight::page(item->name);
                if (vector || page) {
                    gtk_button_set_label(GTK_BUTTON(insight), ("Open " + (vector ? std::string("Vector Lab") : page->title)).c_str());
                    gtk_widget_set_visible(insight, true);
                }
            }
            for (size_t i = 0; i < verbs.size(); ++i) {
                gtk_widget_set_visible(actions[i], online);
                gtk_widget_set_sensitive(actions[i], item && allowed &&
                    Database::extensionPlan(verbs[i], item->name, items).has_value());
            }
        }

        void applyFilters(const std::string& preserve = {}) {
            const auto previous = preserve.empty() && selected() ? selected()->name : preserve;
            std::unique_ptr<char, decltype(&g_free)> query(g_strdup(gtk_editable_get_text(GTK_EDITABLE(search))), g_free);
            g_strstrip(query.get());
            std::unique_ptr<char, decltype(&g_free)> folded(g_utf8_casefold(query.get(), -1), g_free);
            const auto state = filterStatus();
            auto categoryItem = gtk_drop_down_get_selected_item(GTK_DROP_DOWN(category));
            const std::string chosenCategory = categoryItem && gtk_drop_down_get_selected(GTK_DROP_DOWN(category)) != 0 ?
                gtk_string_object_get_string(GTK_STRING_OBJECT(categoryItem)) : "";
            auto strings = gtk_string_list_new(nullptr);
            matches.clear();
            guint selectedIndex = 0;
            for (size_t index = 0; index < guide.size(); ++index) {
                const auto& row = guide[index];
                if (!ExtensionGuide::matches(row, folded.get(), chosenCategory, state, online)) continue;
                if (row.server.name == previous) selectedIndex = matches.size();
                matches.push_back(index);
                const auto text = row.title() + " · " + row.label(online);
                gtk_string_list_append(strings, text.c_str());
            }
            gtk_drop_down_set_model(GTK_DROP_DOWN(picker), G_LIST_MODEL(strings));
            gtk_drop_down_set_selected(GTK_DROP_DOWN(picker), matches.empty() ? GTK_INVALID_LIST_POSITION : selectedIndex);
            g_object_unref(strings);
            refresh();
        }

        void showInventory(std::vector<ExtensionInfo> next, bool serverOnline, const std::string& message) {
            const auto previous = selected() ? selected()->name : "";
            const auto previousFilter = filterStatus();
            matches.clear();
            items = std::move(next);
            guide = ExtensionGuide::catalogue(items);
            online = serverOnline;
            auto statuses = gtk_string_list_new(nullptr);
            gtk_string_list_append(statuses, "All");
            if (online) for (auto title : {"Installed", "Ready to install", "Not on this server"})
                gtk_string_list_append(statuses, title);
            gtk_string_list_append(statuses, "Has a visual");
            gtk_drop_down_set_model(GTK_DROP_DOWN(filter), G_LIST_MODEL(statuses));
            gtk_drop_down_set_selected(GTK_DROP_DOWN(filter), online ? static_cast<guint>(previousFilter) :
                previousFilter == ExtensionGuide::Status::visual ? 1 : 0);
            g_object_unref(statuses);
            gtk_label_set_text(GTK_LABEL(notice), message.c_str());
            if (online) {
                const auto installed = std::ranges::count_if(guide, &ExtensionGuide::Row::installed);
                const auto ready = std::ranges::count_if(guide, [](const auto& row) { return row.available() && !row.installed(); });
                const auto updates = std::ranges::count_if(guide, &ExtensionGuide::Row::outdated);
                const auto visuals = std::ranges::count_if(guide, [](const auto& row) { return row.installed() && row.visual(); });
                gtk_label_set_text(GTK_LABEL(summary), (std::to_string(installed) + " installed · " +
                    std::to_string(ready) + " ready to install · " + std::to_string(updates) +
                    " updates · " + std::to_string(visuals) + " with a visual").c_str());
            } else gtk_label_set_text(GTK_LABEL(summary), "Built-in extension guide");
            applyFilters(previous);
        }
    };

    GtkWidget* showExtensionInventory(std::vector<ExtensionInfo> items, const std::string& message, bool online = true) {
        auto modal = queryWindow("PostgreSQL extensions", 750, 490);
        auto root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(root, 14);
        gtk_window_set_child(GTK_WINDOW(modal), root);
        gtk_box_append(GTK_BOX(root), label(gtk_label_get_text(GTK_LABEL(endpoint))));
        auto summary = label("");
        gtk_box_append(GTK_BOX(root), summary);
        auto filters = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        auto search = gtk_search_entry_new();
        gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(search), "Search extensions");
        gtk_widget_set_hexpand(search, true);
        gtk_box_append(GTK_BOX(filters), search);
        auto filter = gtk_drop_down_new(nullptr, nullptr);
        gtk_accessible_update_property(GTK_ACCESSIBLE(filter), GTK_ACCESSIBLE_PROPERTY_LABEL, "Filter by status", -1);
        gtk_box_append(GTK_BOX(filters), filter);
        auto categories = gtk_string_list_new(nullptr);
        gtk_string_list_append(categories, "All categories");
        std::set<std::string> categoryNames{"Other"};
        for (const auto& entry : ExtensionGuide::entries()) categoryNames.insert(entry.category);
        for (const auto& category : categoryNames) gtk_string_list_append(categories, category.c_str());
        auto category = gtk_drop_down_new(G_LIST_MODEL(categories), nullptr);
        gtk_accessible_update_property(GTK_ACCESSIBLE(category), GTK_ACCESSIBLE_PROPERTY_LABEL, "Filter by category", -1);
        gtk_box_append(GTK_BOX(filters), category);
        auto reload = gtk_button_new_with_label("Refresh inventory");
        gtk_box_append(GTK_BOX(filters), reload);
        gtk_box_append(GTK_BOX(root), filters);
        auto picker = gtk_drop_down_new(nullptr, nullptr);
        gtk_accessible_update_property(GTK_ACCESSIBLE(picker), GTK_ACCESSIBLE_PROPERTY_LABEL, "Extensions", -1);
        gtk_box_append(GTK_BOX(root), picker);
        auto details = label("");
        gtk_label_set_wrap(GTK_LABEL(details), true);
        gtk_label_set_selectable(GTK_LABEL(details), true);
        gtk_box_append(GTK_BOX(root), scroller(details));
        auto docs = gtk_link_button_new_with_label("", "Documentation");
        gtk_widget_set_halign(docs, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(root), docs);
        auto notice = label(message);
        gtk_label_set_wrap(GTK_LABEL(notice), true);
        gtk_box_append(GTK_BOX(root), notice);
        auto editable = gtk_check_button_new_with_label("Enable extension changes");
        gtk_widget_set_sensitive(editable, pending.empty());
        gtk_box_append(GTK_BOX(root), editable);
        auto buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        auto panel = new ExtensionPanel{this, modal, picker, details, editable, search, category, filter, docs, summary, notice, reload};
        g_object_set_data_full(G_OBJECT(modal), "extension-panel", panel,
            +[](gpointer data) { delete static_cast<ExtensionPanel*>(data); });
        for (size_t i = 0; i < panel->verbs.size(); ++i) {
            auto button = gtk_button_new_with_label((std::string(extensionActionName(panel->verbs[i])) + "…").c_str());
            panel->actions[i] = button;
            g_object_set_data(G_OBJECT(button), "verb", GSIZE_TO_POINTER(i));
            g_signal_connect(button, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                auto panel = static_cast<ExtensionPanel*>(data);
                auto selected = panel->selected();
                if (!selected || !panel->online || panel->loading || !panel->owner->pending.empty() ||
                    !gtk_check_button_get_active(GTK_CHECK_BUTTON(panel->editable))) return;
                auto index = GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(button), "verb"));
                auto plan = Database::extensionPlan(panel->verbs[index], selected->name, panel->items);
                if (plan) panel->owner->confirmExtension(std::move(*plan), GTK_WINDOW(panel->window));
            }), panel);
            gtk_box_append(GTK_BOX(buttons), button);
        }
        panel->insight = gtk_button_new_with_label("Open view");
        gtk_box_append(GTK_BOX(buttons), panel->insight);
        g_signal_connect_swapped(panel->insight, "clicked", G_CALLBACK(+[](ExtensionPanel* panel) {
            const auto* selected = panel->selected();
            if (!selected || selected->installed.empty() || panel->owner->busy) return;
            if (selected->name == "vector" || selected->name == "vectorscale") {
                auto owner = panel->owner;
                gtk_window_destroy(GTK_WINDOW(panel->window));
                owner->openVectorLab();
            } else if (auto page = ExtensionInsight::page(selected->name)) {
                panel->owner->showExtensionInsight(panel->window, selected->name, std::move(*page));
            }
        }), panel);
        panel->footprint = gtk_button_new_with_label("Footprint and settings");
        gtk_box_append(GTK_BOX(buttons), panel->footprint);
        g_signal_connect_swapped(panel->footprint, "clicked", G_CALLBACK(+[](ExtensionPanel* panel) {
            const auto row = panel->chosen();
            if (panel->online && !panel->loading && row && row->installed())
                panel->owner->showExtensionDiagnostics(GTK_WINDOW(panel->window), row->server.name);
        }), panel);
        auto close = gtk_button_new_with_label("Close");
        gtk_box_append(GTK_BOX(buttons), close);
        gtk_box_append(GTK_BOX(root), buttons);
        g_signal_connect_swapped(close, "clicked", G_CALLBACK(gtk_window_destroy), modal);
        g_signal_connect_swapped(editable, "toggled", G_CALLBACK(+[](ExtensionPanel* panel) { panel->refresh(); }), panel);
        g_signal_connect(picker, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            static_cast<ExtensionPanel*>(data)->refresh();
        }), panel);
        g_signal_connect_swapped(reload, "clicked", G_CALLBACK(+[](ExtensionPanel* panel) {
            panel->owner->refreshExtensionInventory(GTK_WINDOW(panel->window));
        }), panel);
        g_signal_connect_swapped(search, "changed", G_CALLBACK(+[](ExtensionPanel* panel) { panel->applyFilters(); }), panel);
        for (auto choice : {category, filter})
            g_signal_connect(choice, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
                static_cast<ExtensionPanel*>(data)->applyFilters();
            }), panel);
        panel->showInventory(std::move(items), online, message);
        gtk_window_present(GTK_WINDOW(modal));
        return modal;
    }

    void refreshExtensionInventory(GtkWindow* modal, std::string message = {}) {
        if (uri.empty() || busy) return;
        auto panel = static_cast<ExtensionPanel*>(g_object_get_data(G_OBJECT(modal), "extension-panel"));
        panel->loading = true;
        gtk_check_button_set_active(GTK_CHECK_BUTTON(panel->editable), false);
        panel->refresh();
        gtk_label_set_text(GTK_LABEL(panel->notice), "Reading PostgreSQL extensions…");
        auto items = std::make_shared<std::vector<ExtensionInfo>>();
        auto failure = std::make_shared<std::string>();
        std::shared_ptr<GtkWindow> keep(GTK_WINDOW(g_object_ref(modal)), g_object_unref);
        execute(uri, [items, failure](Database& db) {
            try { *items = db.extensionInventory(); }
            catch (const std::exception& error) { *failure = error.what(); }
            return Result{};
        }, [this, items, failure, keep, panel, message = std::move(message)](Result) {
            if (failure->empty()) {
                std::vector<std::string> installed;
                for (const auto& item : *items) if (!item.installed.empty()) installed.push_back(item.name);
                setInstalledExtensions(installed);
            }
            if (!gtk_widget_get_visible(GTK_WIDGET(keep.get()))) return;
            panel->loading = false;
            panel->showInventory(std::move(*items), failure->empty(),
                failure->empty() ? message : "Could not load server extensions. " + *failure);
        });
    }

    void showExtensionDiagnostics(GtkWindow* parent, const std::string& name) {
        if (busy || uri.empty()) return;
        const auto heading = name + " · Footprint and settings";
        const auto modal = GTK_WINDOW(queryWindow(heading.c_str(), 740, 485));
        gtk_window_set_transient_for(modal, parent);
        auto root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(root, 14);
        gtk_window_set_child(modal, root);
        gtk_box_append(GTK_BOX(root), label("Read only"));
        auto progress = label("Reading PostgreSQL…");
        gtk_box_append(GTK_BOX(root), progress);
        auto tabs = gtk_notebook_new();
        gtk_widget_set_vexpand(tabs, true);
        gtk_widget_set_visible(tabs, false);
        gtk_box_append(GTK_BOX(root), tabs);
        auto close = actionButton(root, "Close", [modal] { gtk_window_destroy(modal); });
        gtk_widget_set_halign(close, GTK_ALIGN_END);
        gtk_window_present(modal);

        struct Report { ExtensionFootprint footprint; Result settings; std::string footprintError, settingsError; };
        auto report = std::make_shared<Report>();
        std::shared_ptr<GtkWindow> keep(GTK_WINDOW(g_object_ref(modal)), g_object_unref);
        perform(uri, [report, name](const auto& address, const auto& credential) {
            try { report->footprint = Database(address, credential).extensionFootprint(name); }
            catch (const std::exception& error) { report->footprintError = error.what(); }
            try { report->settings = Database(address, credential).extensionSettings(name); }
            catch (const std::exception& error) { report->settingsError = error.what(); }
            return Result{};
        }, [report, keep, tabs, progress, name](Result) {
            if (!gtk_widget_get_visible(GTK_WIDGET(keep.get()))) return;
            const auto append = [&](const char* title, Result rows, const std::string& error, const char* empty) {
                auto section = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
                pad(section, 10);
                if (!error.empty() || rows.rows.empty()) {
                    auto message = label(error.empty() ? empty : error);
                    gtk_label_set_wrap(GTK_LABEL(message), true);
                    gtk_label_set_selectable(GTK_LABEL(message), true);
                    gtk_box_append(GTK_BOX(section), message);
                } else {
                    if (rows.truncated) gtk_box_append(GTK_BOX(section), label("Showing the first 200 rows."));
                    auto data = new Result(std::move(rows));
                    auto grid = relationalGrid(*data);
                    g_object_set_data_full(G_OBJECT(grid), "extension-rows", data, +[](gpointer value) {
                        delete static_cast<Result*>(value);
                    });
                    gtk_box_append(GTK_BOX(section), scroller(grid));
                }
                gtk_notebook_append_page(GTK_NOTEBOOK(tabs), section, label(title));
            };
            append("Objects", std::move(report->footprint.counts), report->footprintError, "No objects are recorded for this extension.");
            append("Columns", std::move(report->footprint.columns), report->footprintError, "No readable columns use this extension’s types.");
            if (name == "vector" || name == "vectorscale") {
                auto sizes = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
                pad(sizes, 10);
                double largest = 0;
                size_t shown = 0;
                for (const auto& row : report->footprint.indexes.rows) {
                    if (row[2] != "hnsw" && row[2] != "ivfflat" && row[2] != "diskann") continue;
                    if (shown == 15) break;
                    const auto bytes = std::stod(row[4]);
                    if (shown++ == 0) {
                        largest = std::max(1.0, bytes);
                        gtk_box_append(GTK_BOX(sizes), label("Largest approximate vector indexes"));
                    }
                    const auto title = row[1] + " · " + row[0];
                    auto bar = gtk_progress_bar_new();
                    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(bar), bytes / largest);
                    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(bar), true);
                    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(bar), row[3].c_str());
                    gtk_accessible_update_property(GTK_ACCESSIBLE(bar), GTK_ACCESSIBLE_PROPERTY_LABEL, title.c_str(),
                        GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT, row[3].c_str(), -1);
                    gtk_box_append(GTK_BOX(sizes), label(title));
                    gtk_box_append(GTK_BOX(sizes), bar);
                    auto detail = label(row[2] + " · " + row[5] + " · " + row[6] + " · " + row[7] + " · " + row[8] + " scans");
                    gtk_label_set_wrap(GTK_LABEL(detail), true);
                    gtk_box_append(GTK_BOX(sizes), detail);
                }
                if (!shown)
                    gtk_box_append(GTK_BOX(sizes), label(report->footprintError.empty() ?
                        "No readable tables have an approximate vector index." : report->footprintError));
                gtk_notebook_append_page(GTK_NOTEBOOK(tabs), scroller(sizes), label("Index size"));
            }
            append("Indexes", std::move(report->footprint.indexes), report->footprintError, "No readable tables have an index that uses this extension.");
            append("Settings", std::move(report->settings), report->settingsError, "There are no registered settings for this extension in this session.");
            gtk_widget_set_visible(progress, false);
            gtk_widget_set_visible(tabs, true);
        }, password);
    }

    struct InsightPanel {
        Workspace* owner;
        GWeakRef window;
        std::string name;
        ExtensionInsight page;
        GtkWidget *mode{}, *load{}, *first{}, *second{}, *body{}, *notice{}, *plot{};
        bool closed = false;

        ~InsightPanel() { g_weak_ref_clear(&window); }

        bool alive() {
            if (closed) return false;
            auto modal = g_weak_ref_get(&window);
            if (!modal) return false;
            g_object_unref(modal);
            return true;
        }

        void busy(bool value) const {
            for (auto widget : {mode, load, first, second, body})
                if (widget) gtk_widget_set_sensitive(widget, !value);
        }

        void clear() {
            while (auto child = gtk_widget_get_first_child(body)) gtk_box_remove(GTK_BOX(body), child);
            plot = nullptr;
        }
    };

    void showExtensionInsight(GtkWidget* inventory, std::string name, ExtensionInsight page) {
        auto modal = queryWindow(page.title.c_str(), 910, 590);
        gtk_window_set_transient_for(GTK_WINDOW(modal), GTK_WINDOW(inventory));
        auto panel = std::make_shared<InsightPanel>();
        panel->owner = this;
        panel->name = std::move(name);
        panel->page = std::move(page);
        g_weak_ref_init(&panel->window, G_OBJECT(modal));
        using PanelRef = std::shared_ptr<InsightPanel>;
        auto handle = new PanelRef(panel);
        g_object_set_data_full(G_OBJECT(modal), "extension-insight", handle,
            +[](gpointer data) { delete static_cast<PanelRef*>(data); });
        g_signal_connect(modal, "close-request", G_CALLBACK(+[](GtkWindow*, gpointer data) -> gboolean {
            (*static_cast<PanelRef*>(data))->closed = true;
            return false;
        }), handle);
        auto root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(root, 14);
        gtk_window_set_child(GTK_WINDOW(modal), root);
        gtk_box_append(GTK_BOX(root), label(std::string(gtk_label_get_text(GTK_LABEL(endpoint))) + " · Read-only"));
        auto note = label(panel->page.note);
        gtk_label_set_wrap(GTK_LABEL(note), true);
        gtk_box_append(GTK_BOX(root), note);
        auto controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        if (panel->page.sections.size() > 1) {
            auto titles = gtk_string_list_new(nullptr);
            for (const auto& section : panel->page.sections) gtk_string_list_append(titles, section.title.c_str());
            panel->mode = gtk_drop_down_new(G_LIST_MODEL(titles), nullptr);
            gtk_box_append(GTK_BOX(controls), panel->mode);
            g_signal_connect(panel->mode, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
                auto panel = *static_cast<PanelRef*>(data);
                panel->owner->loadExtensionInsight(panel);
            }), handle);
        }
        if (panel->name == "pg_trgm") {
            panel->first = gtk_entry_new();
            panel->second = gtk_entry_new();
            for (auto field : {panel->first, panel->second}) {
                gtk_entry_set_max_length(GTK_ENTRY(field), 200);
                gtk_box_append(GTK_BOX(controls), field);
            }
            gtk_entry_set_placeholder_text(GTK_ENTRY(panel->first), "First text");
            gtk_entry_set_placeholder_text(GTK_ENTRY(panel->second), "Second text");
            gtk_editable_set_text(GTK_EDITABLE(panel->first), "postgres");
            gtk_editable_set_text(GTK_EDITABLE(panel->second), "postgers");
        }
        panel->load = gtk_button_new_with_label(panel->first ? "Compare" : "Refresh");
        gtk_box_append(GTK_BOX(controls), panel->load);
        g_signal_connect(panel->load, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->loadExtensionInsight(panel);
        }), handle);
        gtk_box_append(GTK_BOX(root), controls);
        panel->notice = label("");
        gtk_label_set_wrap(GTK_LABEL(panel->notice), true);
        gtk_label_set_selectable(GTK_LABEL(panel->notice), true);
        gtk_box_append(GTK_BOX(root), panel->notice);
        panel->body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_box_append(GTK_BOX(root), scroller(panel->body));
        gtk_window_present(GTK_WINDOW(modal));
        loadExtensionInsight(panel);
    }

    void loadExtensionInsight(const std::shared_ptr<InsightPanel>& panel) {
        if (busy || uri.empty()) return;
        size_t mode = panel->mode ? gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->mode)) : 0;
        if (mode >= panel->page.sections.size()) return;
        std::string first = panel->first ? gtk_editable_get_text(GTK_EDITABLE(panel->first)) : "";
        std::string second = panel->second ? gtk_editable_get_text(GTK_EDITABLE(panel->second)) : "";
        panel->busy(true);
        panel->clear();
        gtk_label_set_text(GTK_LABEL(panel->notice), "Reading PostgreSQL…");
        struct InsightRefresh {
            std::optional<std::vector<std::string>> installed;
            bool removed = false;
            std::string error;
        };
        auto refresh = std::make_shared<InsightRefresh>();
        perform(uri, [name = panel->name, mode, first, second, refresh](const auto& address, const auto& credential) {
            try {
                auto result = Database(address, credential).refreshExtensionInsight(name, mode, first, second, refresh->installed);
                if (result) return std::move(*result);
                refresh->removed = true;
            } catch (const std::runtime_error& error) {
                refresh->error = error.what();
            }
            return Result{};
        }, [this, panel, mode, refresh](Result result) {
            if (refresh->installed) setInstalledExtensions(*refresh->installed);
            if (!panel->alive()) return;
            if (refresh->removed) {
                auto modal = GTK_WINDOW(g_weak_ref_get(&panel->window));
                auto inventory = gtk_window_get_transient_for(modal);
                const auto notice = panel->name + " is no longer installed in this database.";
                panel->closed = true;
                gtk_window_destroy(modal);
                g_object_unref(modal);
                if (inventory && g_object_get_data(G_OBJECT(inventory), "extension-panel")) {
                    refreshExtensionInventory(inventory, notice);
                } else openExtensions(notice);
                return;
            }
            panel->busy(false);
            if (!refresh->error.empty()) {
                gtk_label_set_text(GTK_LABEL(panel->notice), refresh->error.c_str());
            } else if (result.rows.empty()) {
                gtk_label_set_text(GTK_LABEL(panel->notice), "No rows visible in this view.");
            } else {
                gtk_label_set_text(GTK_LABEL(panel->notice), "");
                if (panel->name == "pg_trgm") showTrigrams(*panel, result.rows.front());
                else showInsightTable(panel, mode, std::move(result));
            }
        }, password);
    }

    void showInsightTable(const std::shared_ptr<InsightPanel>& panel, size_t mode, Result result) {
        if (const auto& chart = panel->page.sections[mode].chart) {
            const auto bars = chart->bars(result.rows);
            if (!bars.empty()) {
                const auto peak = std::max(1e-9, std::ranges::max(bars, {}, &ExtensionInsight::Chart::Bar::value).value);
                auto expander = gtk_expander_new(chart->title.c_str());
                gtk_expander_set_expanded(GTK_EXPANDER(expander), true);
                auto list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
                for (const auto& bar : bars) {
                    auto name = label(bar.label);
                    gtk_label_set_single_line_mode(GTK_LABEL(name), true);
                    gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
                    gtk_widget_set_tooltip_text(name, bar.label.c_str());
                    auto indicator = gtk_progress_bar_new();
                    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(indicator), bar.value / peak);
                    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(indicator), true);
                    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(indicator), bar.display.c_str());
                    gtk_accessible_update_property(GTK_ACCESSIBLE(indicator), GTK_ACCESSIBLE_PROPERTY_LABEL, bar.label.c_str(),
                        GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT, bar.display.c_str(), -1);
                    gtk_box_append(GTK_BOX(list), name);
                    gtk_box_append(GTK_BOX(list), indicator);
                }
                auto scroll = scroller(list);
                gtk_widget_set_vexpand(scroll, false);
                gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), true);
                gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 200);
                gtk_expander_set_child(GTK_EXPANDER(expander), scroll);
                gtk_box_append(GTK_BOX(panel->body), expander);
            }
        }
        auto grid = gtk_grid_new();
        gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
        gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
        gtk_box_append(GTK_BOX(panel->body), grid);
        for (size_t i = 0; i < result.columns.size(); ++i) {
            auto title = label(result.columns[i]);
            gtk_widget_add_css_class(title, "column-heading");
            gtk_grid_attach(GTK_GRID(grid), title, i + 1, 0, 1, 1);
        }
        struct RowAction { std::weak_ptr<InsightPanel> panel; std::vector<std::string> row; };
        for (size_t i = 0; i < result.rows.size(); ++i) {
            auto& row = result.rows[i];
            for (size_t j = 0; j < row.size(); ++j) {
                auto text = label(row[j]);
                gtk_label_set_selectable(GTK_LABEL(text), true);
                gtk_label_set_max_width_chars(GTK_LABEL(text), j == 0 ? 64 : 32);
                gtk_label_set_ellipsize(GTK_LABEL(text), PANGO_ELLIPSIZE_END);
                gtk_widget_set_tooltip_text(text, row[j].c_str());
                gtk_grid_attach(GTK_GRID(grid), text, j + 1, i + 1, 1, 1);
            }
            const bool spatial = panel->name == "postgis";
            const bool queryDraft = panel->name == "pg_stat_statements" && mode == 0 && row[0] != "NULL" &&
                row[0] != "<insufficient privilege>" && !row[0].empty();
            if (!spatial && !queryDraft) continue;
            auto action = gtk_button_new_with_label(spatial ? "Plot sample" : "Open SQL draft");
            auto command = new RowAction{panel, std::move(row)};
            g_object_set_data_full(G_OBJECT(action), "extension-row", command,
                +[](gpointer data) { delete static_cast<RowAction*>(data); });
            g_signal_connect(action, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
                auto& command = *static_cast<RowAction*>(data);
                auto panel = command.panel.lock();
                if (!panel || !panel->alive() || panel->owner->busy) return;
                if (panel->name == "postgis") panel->owner->plotSpatialInsight(panel, command.row);
                else {
                    panel->owner->addTab(SQLDraft{"Tracked statement", "-- Replace any PostgreSQL parameter placeholders before running.\n" + command.row[0]});
                    auto modal = static_cast<GtkWindow*>(g_weak_ref_get(&panel->window));
                    if (modal) {
                        auto parent = gtk_window_get_transient_for(modal);
                        gtk_window_destroy(modal);
                        if (parent) gtk_window_destroy(parent);
                        g_object_unref(modal);
                    }
                }
            }), command);
            gtk_grid_attach(GTK_GRID(grid), action, 0, i + 1, 1, 1);
        }
    }

    void showTrigrams(const InsightPanel& panel, const std::vector<std::string>& row) {
        gtk_box_append(GTK_BOX(panel.body), label("Similarity " + row[0] + " · Word similarity " + row[1] +
            " · " + row[6] + " shared trigrams"));
        if (row[2] != "NULL") gtk_box_append(GTK_BOX(panel.body), label(
            (row[3] == "t" ? "Meets the match threshold of " : "Below the match threshold of ") + row[2] + "."));
        std::unique_ptr<char*, decltype(&g_strfreev)> left(g_strsplit(row[4].c_str(), "\x1f", -1), g_strfreev);
        std::unique_ptr<char*, decltype(&g_strfreev)> right(g_strsplit(row[5].c_str(), "\x1f", -1), g_strfreev);
        auto chips = [body = panel.body](const char* heading, char** values, char** other) {
            gtk_box_append(GTK_BOX(body), label(heading));
            auto line = gtk_flow_box_new();
            gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(line), GTK_SELECTION_NONE);
            gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(line), 12);
            for (; *values; ++values) {
                std::string token;
                for (const char* letter = *values; *letter; ++letter) token += *letter == ' ' ? "·" : std::string(1, *letter);
                bool shared = g_strv_contains(const_cast<const char* const*>(other), *values);
                auto chip = label(token);
                gtk_widget_add_css_class(chip, "monospace");
                if (shared) gtk_widget_add_css_class(chip, "success");
                gtk_accessible_update_property(GTK_ACCESSIBLE(chip), GTK_ACCESSIBLE_PROPERTY_LABEL,
                    (token + (shared ? ", shared" : "")).c_str(), -1);
                pad(chip, 5);
                gtk_flow_box_append(GTK_FLOW_BOX(line), chip);
            }
            gtk_box_append(GTK_BOX(body), line);
        };
        chips("First text", left.get(), right.get());
        chips("Second text", right.get(), left.get());
    }

    void plotSpatialInsight(const std::shared_ptr<InsightPanel>& panel, const std::vector<std::string>& layer) {
        if (panel->plot) {
            gtk_box_remove(GTK_BOX(panel->body), panel->plot);
            panel->plot = nullptr;
        }
        panel->busy(true);
        gtk_label_set_text(GTK_LABEL(panel->notice), "Reading PostGIS sample…");
        perform(uri, [layer](const auto& address, const auto& credential) {
            try { return Database(address, credential).spatialSample(layer); }
            catch (const std::runtime_error& error) {
                Result outcome;
                outcome.rows = {{error.what()}};
                return outcome;
            }
        }, [panel, srid = layer[4]](Result result) {
            if (!panel->alive()) return;
            panel->busy(false);
            if (result.columns.empty()) {
                gtk_label_set_text(GTK_LABEL(panel->notice), result.rows.front().front().c_str());
                return;
            }
            std::vector<ResultChart::Point> points;
            for (const auto& row : result.rows) {
                auto x = ResultChart::number(row[0]), y = ResultChart::number(row[1]);
                if (x && y) points.push_back({row[0], {}, *x, *y});
            }
            if (points.empty()) {
                gtk_label_set_text(GTK_LABEL(panel->notice), "No non-empty geometries in this sample.");
                return;
            }
            auto caption = std::to_string(points.size()) + " centroids · SRID " + srid + " · first 1,000 non-NULL rows";
            gtk_label_set_text(GTK_LABEL(panel->notice), caption.c_str());
            panel->plot = gtk_drawing_area_new();
            gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(panel->plot), 200);
            gtk_accessible_update_property(GTK_ACCESSIBLE(panel->plot), GTK_ACCESSIBLE_PROPERTY_LABEL, caption.c_str(), -1);
            gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(panel->plot), +[](GtkDrawingArea*, cairo_t* cr, int width, int height, gpointer data) {
                auto& sample = *static_cast<std::vector<ResultChart::Point>*>(data);
                auto [minX, maxX] = std::minmax_element(sample.begin(), sample.end(), [](const auto& a, const auto& b) { return a.x < b.x; });
                auto [minY, maxY] = std::minmax_element(sample.begin(), sample.end(), [](const auto& a, const auto& b) { return a.value < b.value; });
                const double centerX = std::midpoint(minX->x, maxX->x), centerY = std::midpoint(minY->value, maxY->value);
                const double spanX = std::max(maxX->x - minX->x, 1e-12), spanY = std::max(maxY->value - minY->value, 1e-12);
                const double scale = std::min(std::max(width - 24.0, 1.0) / spanX, std::max(height - 24.0, 1.0) / spanY);
                ResultChart::ink(cr, 0, .8);
                for (const auto& point : sample) {
                    cairo_arc(cr, width / 2.0 + (point.x - centerX) * scale, height / 2.0 - (point.value - centerY) * scale, 3, 0, 2 * G_PI);
                    cairo_fill(cr);
                }
            }, new std::vector<ResultChart::Point>(std::move(points)), +[](gpointer data) {
                delete static_cast<std::vector<ResultChart::Point>*>(data);
            });
            gtk_box_prepend(GTK_BOX(panel->body), panel->plot);
        }, password);
    }

    void confirmExtension(ExtensionPlan plan, GtkWindow* modal) {
        const char* verb = extensionActionName(plan.action);
        auto alert = gtk_alert_dialog_new("%s %s?", verb, plan.target.name.c_str());
        auto detail = std::string(gtk_label_get_text(GTK_LABEL(endpoint))) + "\n\n" + plan.sql;
        if (activeProduction) detail = "Production connection\n" + detail;
        if (!plan.missing.empty()) {
            detail += "\n\nPostgreSQL will install the missing dependencies";
            for (const auto& extension : plan.missing) detail += " · " + extension;
            detail += "\nTransitive dependencies may also be installed.";
        }
        if (plan.action == ExtensionAction::remove)
            detail += "\n\nPostgreSQL refuses removal when other objects depend on the extension.";
        gtk_alert_dialog_set_detail(alert, detail.c_str());
        const char* buttons[] = {"Cancel", verb, nullptr};
        gtk_alert_dialog_set_buttons(alert, buttons);
        gtk_alert_dialog_set_cancel_button(alert, 0);
        gtk_alert_dialog_set_default_button(alert, 0);
        struct Confirmation {
            Workspace* owner;
            GtkWindow* modal;
            ExtensionPlan plan;
        };
        auto payload = new Confirmation{this, GTK_WINDOW(g_object_ref(modal)), std::move(plan)};
        gtk_alert_dialog_choose(alert, modal, nullptr, +[](GObject* source, GAsyncResult* result, gpointer data) {
            std::unique_ptr<Confirmation> state(static_cast<Confirmation*>(data));
            if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, nullptr) == 1 &&
                    state->owner->pending.empty() && !state->owner->closing) {
                gtk_window_destroy(state->modal);
                state->owner->applyExtension(state->plan);
            }
            g_object_unref(state->modal);
        }, payload);
        g_object_unref(alert);
    }

    void applyExtension(const ExtensionPlan& plan) {
        auto cancellation = std::make_shared<SQLCancellation>(SQLCancellation::Kind::extensionChange);
        auto outcome = std::make_shared<std::string>();
        auto extensions = std::make_shared<std::vector<std::string>>();
        perform(uri, [this, plan, outcome, extensions, cancellation](const auto& address, const auto& credential) {
            Database::applyExtension(address, credential, plan, cancellation.get(), [this, cancellation] {
                showCommitInProgress(cancellation, "Committing extension change…");
            });
            try {
                return Database(address, credential).workspaceCatalogue(*extensions);
            } catch (const std::exception& error) {
                *outcome = error.what();
                return Result{};
            }
        }, [this, outcome, plan, extensions](Result catalog) {
            resultRelation.reset();
            resetHomeSnapshot();
            if (outcome->empty()) {
                fillRelations(catalog);
                setInstalledExtensions(*extensions);
            }
            auto notice = std::string(extensionActionName(plan.action)) + " completed for " + plan.target.name + ".";
            if (!outcome->empty()) notice += " Schema refresh failed. " + *outcome;
            openExtensions(notice);
        }, password, "Applying extension change…", cancellation);
    }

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

    static std::string documentName(GFile* file) {
        std::unique_ptr<char, decltype(&g_free)> name(g_file_get_basename(file), g_free);
        if (!name) return "query.sql";
        if (g_utf8_validate(name.get(), -1, nullptr)) return name.get();
        std::unique_ptr<char, decltype(&g_free)> display(g_filename_display_name(name.get()), g_free);
        return display.get();
    }

    void documentError(GError* error) {
        if (closing || !error || g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED) ||
            g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) return;
        gtk_label_set_text(GTK_LABEL(status), error->message);
    }

    void openSQLDraft(const std::string& name, std::string sql) {
        auto suffix = name.rfind('.');
        auto tabName = suffix == 0 ? name : name.substr(0, suffix);
        switchHome(false);
        addTab(SQLDraft{std::move(tabName), std::move(sql)});
        gtk_widget_grab_focus(queryTabs.back().editor);
        gtk_label_set_text(GTK_LABEL(status), ("Opened " + name + " as a SQL draft.").c_str());
    }

    void openSQLFile() {
        if (busy) return;
        auto dialog = gtk_file_dialog_new();
        gtk_file_dialog_set_title(dialog, "Open SQL file");
        limitSQLFileDialog(dialog);
        busy = true;
        updateControls();
        g_application_hold(G_APPLICATION(app));
        gtk_file_dialog_open(dialog, GTK_WINDOW(window), nullptr, +[](GObject* source, GAsyncResult* result, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            GError* error = nullptr;
            auto file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, &error);
            if (!file) {
                self->documentError(error);
                g_clear_error(&error);
                self->busy = false;
                if (!self->closing) self->updateControls();
                g_application_release(G_APPLICATION(self->app));
                return;
            }
            if (!self->closing) gtk_label_set_text(GTK_LABEL(self->status), "Opening SQL file…");
            g_file_load_bytes_async(file, nullptr, +[](GObject* source, GAsyncResult* result, gpointer data) {
                auto self = static_cast<Workspace*>(data);
                GError* error = nullptr;
                auto file = G_FILE(source);
                std::unique_ptr<GBytes, decltype(&g_bytes_unref)> bytes(g_file_load_bytes_finish(file, result, nullptr, &error), g_bytes_unref);
                self->busy = false;
                if (!self->closing) {
                    if (bytes) {
                        try {
                            gsize size{};
                            auto text = static_cast<const char*>(g_bytes_get_data(bytes.get(), &size));
                            self->openSQLDraft(documentName(file), decodeSQLFile({text ? text : "", size}));
                        } catch (const std::exception& failure) { gtk_label_set_text(GTK_LABEL(self->status), failure.what()); }
                    } else self->documentError(error);
                    self->updateControls();
                }
                g_clear_error(&error);
                g_application_release(G_APPLICATION(self->app));
            }, self);
            g_object_unref(file);
        }, this);
        g_object_unref(dialog);
    }

    void saveDocument(std::string contents, const std::string& name, const char* title, std::string completion) {
        struct Document { Workspace* owner; std::string contents, completion; };
        auto payload = new Document{this, std::move(contents), std::move(completion)};
        auto dialog = gtk_file_dialog_new();
        gtk_file_dialog_set_title(dialog, title);
        gtk_file_dialog_set_initial_name(dialog, name.c_str());
        g_application_hold(G_APPLICATION(app));
        gtk_file_dialog_save(dialog, GTK_WINDOW(window), nullptr, +[](GObject* source, GAsyncResult* result, gpointer data) {
            std::unique_ptr<Document> document(static_cast<Document*>(data));
            auto owner = document->owner;
            GError* error = nullptr;
            auto file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, &error);
            if (!file) {
                owner->documentError(error);
                g_clear_error(&error);
                g_application_release(G_APPLICATION(owner->app));
                return;
            }
            auto bytes = g_bytes_new(document->contents.data(), document->contents.size());
            g_file_replace_contents_bytes_async(file, bytes, nullptr, false, G_FILE_CREATE_NONE, nullptr,
                +[](GObject* source, GAsyncResult* result, gpointer data) {
                    std::unique_ptr<Document> document(static_cast<Document*>(data));
                    auto owner = document->owner;
                    auto file = G_FILE(source);
                    GError* error = nullptr;
                    auto saved = g_file_replace_contents_finish(file, result, nullptr, &error);
                    if (saved && !owner->closing && !owner->busy)
                        gtk_label_set_text(GTK_LABEL(owner->status), (document->completion + " " + documentName(file)).c_str());
                    else if (!owner->busy) owner->documentError(error);
                    g_clear_error(&error);
                    g_application_release(G_APPLICATION(owner->app));
                }, document.release());
            g_bytes_unref(bytes);
            g_object_unref(file);
        }, payload);
        g_object_unref(dialog);
    }

    void saveSQLFile() {
        const auto page = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        if (busy || page < 0 || static_cast<size_t>(page) >= queryTabs.size()) return;
        const auto& tab = queryTabs[page];
        auto name = tab.title;
        std::ranges::replace(name, '/', '_');
        if (!ResultGridOptions::fold(name).ends_with(".sql")) name += ".sql";
        saveDocument(editorContents(tab.editor), name, "Save SQL file", "Saved");
    }

    void exportRows(bool asJSON) {
        if (busy || displayed.columns.empty()) return;
        auto visible = ResultGridOptions::select(displayed, visibleResultRows);
        saveDocument(asJSON ? visible.json() : visible.csv(), asJSON ? "results.json" : "results.csv",
                     "Export displayed rows", "Exported " + std::to_string(visible.rows.size()) + " displayed rows to");
    }

    void copyResultSelection() {
        if (busy) return;
        std::vector<size_t> rows;
        for (const auto row : visibleResultRows) {
            if (checkedRows.empty() ? row == selectedRow : checkedRows.contains(row)) rows.push_back(row);
        }
        if (rows.empty()) return;
        gdk_clipboard_set_text(gtk_widget_get_clipboard(window), displayed.clipboardTable(rows).c_str());
        const auto notice = "Copied " + std::to_string(rows.size()) + (rows.size() == 1 ? " row." : " rows.");
        gtk_label_set_text(GTK_LABEL(status), notice.c_str());
    }

    void copySelectedRow() {
        if (busy || selectedRow >= displayed.rows.size()) return;
        gdk_clipboard_set_text(gtk_widget_get_clipboard(window), displayed.json(selectedRow).c_str());
        gtk_label_set_text(GTK_LABEL(status), "Row copied as JSON.");
    }

    std::function<void(ResultChart::Definition)> chartSave(GtkWidget* editor) {
        if (!editor) return {};
        return [this, editor](ResultChart::Definition definition) {
            auto tab = std::ranges::find(queryTabs, editor, &QueryTab::editor);
            if (tab == queryTabs.end()) return;
            auto chart = std::ranges::find(tab->charts, definition.id, &ResultChart::Definition::id);
            if (chart == tab->charts.end()) tab->charts.push_back(std::move(definition));
            else *chart = std::move(definition);
            flushDrafts();
            updateControls();
        };
    }

    void openNewChart() {
        if (busy || visibleResultRows.empty()) return;
        auto index = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        auto editor = index >= 0 && queryTabs[index].editor == displayedQueryEditor ? displayedQueryEditor : nullptr;
        size_t slot = editor && !queryTabs[index].batch.empty() ? queryTabs[index].selectedResult : 0;
        ResultChart::open(GTK_WINDOW(window), ResultGridOptions::select(displayed, visibleResultRows),
                          {}, slot, chartSave(editor));
    }

    std::optional<Result> chartResult(const QueryTab& tab, size_t slot) const {
        const auto selected = tab.batch.empty() ? 0 : tab.selectedResult;
        if (displayedQueryEditor == tab.editor && slot == selected && !displayed.columns.empty())
            return ResultGridOptions::select(displayed, visibleResultRows);
        if (!tab.batch.empty() && slot < tab.batch.size() && !tab.batch[slot].columns.empty()) return tab.batch[slot];
        if (tab.batch.empty() && slot == 0 && !tab.result.columns.empty()) return tab.result;
        return {};
    }

    void showSavedCharts() {
        auto index = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        if (busy || index < 0 || queryTabs[index].charts.empty()) return;
        const auto& tab = queryTabs[index];
        auto modal = queryWindow("Saved charts", 580, 360);
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(body, 14);
        gtk_window_set_child(GTK_WINDOW(modal), body);
        auto heading = label(tab.title);
        gtk_widget_add_css_class(heading, "title-3");
        gtk_box_append(GTK_BOX(body), heading);
        auto rows = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        for (const auto& chart : tab.charts) {
            auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
            auto fields = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
            auto name = label(chart.title.empty() ? "Chart" : chart.title);
            gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
            auto detail = "Result " + std::to_string(chart.resultSet + 1);
            const auto available = chartResult(tab, chart.resultSet).has_value();
            gtk_box_append(GTK_BOX(fields), name);
            gtk_box_append(GTK_BOX(fields), label(available ? detail : "Run query to load " + detail));
            gtk_widget_set_hexpand(fields, true);
            gtk_box_append(GTK_BOX(row), fields);
            auto open = gtk_button_new_with_label("Open");
            gtk_widget_set_sensitive(open, available);
            auto remove = gtk_button_new_with_label("Remove");
            struct Action {
                Workspace* workspace;
                GtkWindow* modal;
                GtkWidget* editor;
                ResultChart::Definition chart;
            };
            auto action = new Action{this, GTK_WINDOW(modal), tab.editor, chart};
            g_object_set_data_full(G_OBJECT(row), "saved-chart", action, +[](gpointer data) {
                delete static_cast<Action*>(data);
            });
            g_signal_connect_swapped(open, "clicked", G_CALLBACK(+[](Action* selected) {
                const auto action = *selected;
                auto& self = *action.workspace;
                auto tab = std::ranges::find(self.queryTabs, action.editor, &QueryTab::editor);
                if (tab == self.queryTabs.end()) return;
                auto result = self.chartResult(*tab, action.chart.resultSet);
                if (!result) return;
                gtk_window_destroy(action.modal);
                ResultChart::open(GTK_WINDOW(self.window), std::move(*result), action.chart,
                                  action.chart.resultSet, self.chartSave(action.editor));
            }), action);
            g_signal_connect_swapped(remove, "clicked", G_CALLBACK(+[](Action* selected) {
                const auto action = *selected;
                auto& self = *action.workspace;
                auto tab = std::ranges::find(self.queryTabs, action.editor, &QueryTab::editor);
                if (tab == self.queryTabs.end()) return;
                std::erase_if(tab->charts, [&](const auto& current) { return current.id == action.chart.id; });
                gtk_window_destroy(action.modal);
                self.flushDrafts();
                self.updateControls();
                self.showSavedCharts();
            }), action);
            gtk_box_append(GTK_BOX(row), open);
            gtk_box_append(GTK_BOX(row), remove);
            gtk_box_append(GTK_BOX(rows), row);
        }
        gtk_box_append(GTK_BOX(body), scroller(rows));
        auto done = gtk_button_new_with_label("Done");
        gtk_widget_set_halign(done, GTK_ALIGN_END);
        g_signal_connect_swapped(done, "clicked", G_CALLBACK(gtk_window_destroy), modal);
        gtk_box_append(GTK_BOX(body), done);
        gtk_window_present(GTK_WINDOW(modal));
    }

    bool verifyStartupConnectionLibrary() {
        SavedConnection east{"3c5c1544-d3af-4fe2-96b7-55f3b16448f1", "East Yard",
            "postgresql://crew:fixture-only@staging.example/outfitters"};
        east.tag = "cold storage";
        SavedConnection west{"84d3ba08-383a-421d-b053-5a20dc4e2e65", "West Yard",
            "postgresql://crew@testing.example/cowboy"};
        bool saved = false;
        auto modal = queryWindow("Connections fixture", 745, 420);
        ConnectionLibrary::Actions actions;
        actions.save = [&](SavedConnection edited) {
            saved = edited.id == east.id && edited.name == "Renamed Yard" && edited.address == east.address;
            return std::vector{std::move(edited), west};
        };
        auto view = new ConnectionLibrary::View(GTK_WINDOW(modal), {east, west}, east.id, east,
            {{west.id, "Could not reach PostgreSQL."}}, false, std::move(actions));
        g_object_set_data_full(G_OBJECT(modal), "connection-library", view, +[](gpointer data) {
            delete static_cast<ConnectionLibrary::View*>(data);
        });
        view->show();
        auto pane = GTK_PANED(gtk_widget_get_last_child(gtk_window_get_child(GTK_WINDOW(modal))));
        auto search = gtk_widget_get_first_child(gtk_paned_get_start_child(pane));
        auto detail = gtk_paned_get_end_child(pane);
        auto endpoint = gtk_widget_get_first_child(detail);
        auto failureNotice = gtk_widget_get_next_sibling(gtk_widget_get_next_sibling(endpoint));
        gtk_editable_set_text(GTK_EDITABLE(search), "West Yard");
        const bool failed = gtk_widget_get_visible(failureNotice) &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(failureNotice)), "Could not reach PostgreSQL.") == 0;
        gtk_editable_set_text(GTK_EDITABLE(search), "cold OUTFITTERS");
        auto name = gtk_widget_get_next_sibling(failureNotice);
        const bool matched = g_strcmp0(gtk_editable_get_text(GTK_EDITABLE(name)), "East Yard") == 0 &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(endpoint)), "crew @ staging.example / outfitters") == 0 &&
            !gtk_widget_get_visible(failureNotice);
        gtk_editable_set_text(GTK_EDITABLE(name), "Renamed Yard");
        auto buttons = gtk_widget_get_prev_sibling(gtk_widget_get_last_child(detail));
        auto open = gtk_widget_get_prev_sibling(gtk_widget_get_last_child(buttons));
        const bool canOpen = gtk_widget_get_sensitive(open) &&
            g_strcmp0(gtk_button_get_label(GTK_BUTTON(open)), "Open workspace") == 0 &&
            !gtk_widget_get_sensitive(gtk_widget_get_last_child(buttons));
        g_signal_emit_by_name(gtk_widget_get_first_child(buttons), "clicked");
        gtk_window_destroy(GTK_WINDOW(modal));
        return failed && matched && canOpen && saved;
    }

    bool verifyStartupConnectionEditor() {
        const std::string previousAddress = gtk_editable_get_text(GTK_EDITABLE(entry));
        gtk_editable_set_text(GTK_EDITABLE(passwordEntry), "quick-connection-fixture");
        gtk_editable_set_text(GTK_EDITABLE(entry), "postgresql://fixture@other.example.invalid/postgres");
        const bool quickRouteEdit = !*gtk_editable_get_text(GTK_EDITABLE(passwordEntry));
        gtk_editable_set_text(GTK_EDITABLE(entry), previousAddress.c_str());
        auto modal = queryWindow("Connection editor fixture", 560, 505);
        auto view = new ConnectionEditor::View(GTK_WINDOW(modal), G_APPLICATION(app), {}, {});
        g_object_set_data_full(G_OBJECT(modal), "connection-editor", view, +[](gpointer data) {
            delete static_cast<ConnectionEditor::View*>(data);
        });
        view->show();
        auto body = gtk_window_get_child(GTK_WINDOW(modal));
        auto scroll = gtk_widget_get_first_child(body);
        auto fields = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroll));
        if (GTK_IS_VIEWPORT(fields)) fields = gtk_viewport_get_child(GTK_VIEWPORT(fields));
        auto port = gtk_grid_get_child_at(GTK_GRID(fields), 1, 2);
        gtk_editable_set_text(GTK_EDITABLE(port), "66000");
        auto buttons = gtk_widget_get_last_child(body);
        g_signal_emit_by_name(gtk_widget_get_first_child(buttons), "clicked");
        const auto notice = gtk_widget_get_first_child(gtk_widget_get_prev_sibling(buttons));
        const auto invalidPgPort = g_str_has_prefix(gtk_label_get_text(GTK_LABEL(notice)), "Enter a PostgreSQL port");
        gtk_editable_set_text(GTK_EDITABLE(port), "5432");
        auto expander = gtk_grid_get_child_at(GTK_GRID(fields), 0, 11);
        auto ssh = gtk_expander_get_child(GTK_EXPANDER(expander));
        gtk_check_button_set_active(GTK_CHECK_BUTTON(gtk_grid_get_child_at(GTK_GRID(ssh), 1, 0)), TRUE);
        gtk_editable_set_text(GTK_EDITABLE(gtk_grid_get_child_at(GTK_GRID(ssh), 1, 1)), "127.0.0.1");
        gtk_editable_set_text(GTK_EDITABLE(gtk_grid_get_child_at(GTK_GRID(ssh), 1, 2)), "67890");
        gtk_editable_set_text(GTK_EDITABLE(gtk_grid_get_child_at(GTK_GRID(ssh), 1, 3)), "cowboy");
        g_signal_emit_by_name(gtk_widget_get_first_child(buttons), "clicked");
        const auto invalidSshPort = g_str_has_prefix(gtk_label_get_text(GTK_LABEL(notice)), "Enter an SSH host");
        auto transfer = gtk_grid_get_child_at(GTK_GRID(fields), 0, 13);
        auto row = gtk_expander_get_child(GTK_EXPANDER(transfer));
        auto source = gtk_widget_get_first_child(row);
        gtk_editable_set_text(GTK_EDITABLE(source),
            "Host=db.example;User ID=crew;SSL Mode=VerifyFull;Password=fixture;Root Certificate=/tmp/root.pem");
        g_signal_emit_by_name(gtk_widget_get_next_sibling(source), "clicked");
        auto certPanel = gtk_expander_get_child(GTK_EXPANDER(gtk_grid_get_child_at(GTK_GRID(fields), 0, 12)));
        auto cert = gtk_widget_get_first_child(gtk_grid_get_child_at(GTK_GRID(certPanel), 1, 0));
        auto postgresPassword = GTK_EDITABLE(gtk_grid_get_child_at(GTK_GRID(fields), 1, 5));
        auto sshPassword = GTK_EDITABLE(gtk_grid_get_child_at(GTK_GRID(ssh), 1, 5));
        const auto passwordIs = [](GtkEditable* input, const char* expected) {
            return g_strcmp0(gtk_editable_get_text(input), expected) == 0;
        };
        const auto imported = g_strcmp0(gtk_editable_get_text(GTK_EDITABLE(source)), "") == 0 &&
            g_strcmp0(gtk_editable_get_text(GTK_EDITABLE(cert)), "/tmp/root.pem") == 0 &&
            passwordIs(postgresPassword, "fixture");
        gtk_editable_set_text(sshPassword, "ssh-fixture");
        gtk_editable_set_text(GTK_EDITABLE(gtk_grid_get_child_at(GTK_GRID(fields), 1, 0)), "Renamed fixture");
        const bool nonRouteEdit = passwordIs(postgresPassword, "fixture") && passwordIs(sshPassword, "ssh-fixture");
        gtk_editable_set_text(GTK_EDITABLE(gtk_grid_get_child_at(GTK_GRID(fields), 1, 1)), "other.example.invalid");
        const bool hostEdit = passwordIs(postgresPassword, "") && passwordIs(sshPassword, "ssh-fixture");
        gtk_editable_set_text(GTK_EDITABLE(source), "postgresql://crew:new-fixture@imported.example.invalid/postgres?sslmode=require");
        g_signal_emit_by_name(gtk_widget_get_next_sibling(source), "clicked");
        const bool newImport = passwordIs(postgresPassword, "new-fixture") && passwordIs(sshPassword, "ssh-fixture");
        gtk_editable_set_text(GTK_EDITABLE(gtk_grid_get_child_at(GTK_GRID(ssh), 1, 1)), "other-bastion.example.invalid");
        const bool sshEdit = passwordIs(postgresPassword, "") && passwordIs(sshPassword, "");
        gtk_editable_set_text(postgresPassword, "another-fixture");
        gtk_editable_set_text(sshPassword, "same-bastion-fixture");
        gtk_editable_set_text(GTK_EDITABLE(cert), "/tmp/another-root.pem");
        const bool certificateEdit = passwordIs(postgresPassword, "") && passwordIs(sshPassword, "same-bastion-fixture");
        gtk_window_destroy(GTK_WINDOW(modal));
        return quickRouteEdit && invalidPgPort && invalidSshPort && imported && nonRouteEdit && hostEdit && newImport && sshEdit && certificateEdit;
    }

    bool verifyStartupActivity() {
        constexpr auto archivedId = "692361aa-317e-4f00-81b7-125dec63ce15";
        store.saveWorkspace(archivedId, {{{"Archived draft", "SELECT 12"}}, 0, 2,
            {{"SELECT 'archived query'", false, 2800000, 1, 42}}});
        auto modal = showActivity(true);
        if (!modal) return false;
        auto panel = static_cast<ActivityPanel*>(g_object_get_data(G_OBJECT(modal), "activity-panel"));
        const bool guarded = !gtk_widget_get_sensitive(panel->clear);
        const auto previousWritable = workspaceWritable;
        auto originalHistory = history;
        workspaceWritable = true;
        renderActivityHistory(*panel);
        const auto first = gtk_widget_get_first_child(panel->entries);
        const bool populated = GTK_IS_BOX(first) && gtk_widget_get_sensitive(panel->clear);
        const auto metadata = populated ? gtk_widget_get_last_child(gtk_widget_get_first_child(first)) : nullptr;
        const bool showsTiming = GTK_IS_LABEL(metadata) && g_str_has_suffix(gtk_label_get_text(GTK_LABEL(metadata)), " · 38 ms");
        gtk_editable_set_text(GTK_EDITABLE(panel->search), "missing-query");
        const auto empty = gtk_widget_get_first_child(panel->entries);
        const bool filtered = GTK_IS_LABEL(empty) &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(empty)), "No queries match this search.") == 0;
        gtk_editable_set_text(GTK_EDITABLE(panel->search), "");
        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->scope), 1);
        auto archivedRow = gtk_widget_get_first_child(panel->entries);
        const bool spansWorkspaces = GTK_IS_BOX(archivedRow) &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(panel->historySummary)), "All connections · 2 of 2 entries") == 0 &&
            g_str_has_prefix(gtk_label_get_text(GTK_LABEL(gtk_widget_get_last_child(gtk_widget_get_first_child(archivedRow)))),
                "Removed connection · 1 rows");
        g_signal_emit_by_name(panel->clear, "clicked");
        const bool confirmsScope = gtk_revealer_get_reveal_child(GTK_REVEALER(panel->confirm)) &&
            g_str_has_prefix(gtk_label_get_text(GTK_LABEL(panel->confirmText)), "Clear query history from all connections");
        const auto clearButton = gtk_widget_get_last_child(gtk_revealer_get_child(GTK_REVEALER(panel->confirm)));
        g_signal_emit_by_name(clearButton, "clicked");
        auto retained = store.workspace(archivedId);
        const bool cleared = history.empty() && retained && retained->history.empty() &&
            retained->drafts.front().sql == "SELECT 12" && !gtk_widget_get_sensitive(panel->clear);
        auto fixture = Result{};
        fixture.columns = {"state", "wait_event_type"};
        fixture.rows = {{"idle in transaction", ""}, {"active", "Lock"}, {"", ""}};
        renderActivitySessions(*panel, fixture);
        const bool counted = g_str_has_prefix(gtk_label_get_text(GTK_LABEL(panel->sessionSummary)),
            "3 sessions · 1 active · 1 idle · 1 waiting on locks");
        gtk_window_destroy(GTK_WINDOW(modal));
        store.saveWorkspace(activeProfile, workspaceSnapshot(originalHistory));
        history = std::move(originalHistory);
        updateHome();
        workspaceWritable = previousWritable;
        const auto passed = guarded && populated && showsTiming && filtered && spansWorkspaces && confirmsScope && cleared && counted;
        if (!passed) g_printerr("Activity history regression (guard=%d, current=%d, timing=%d, search=%d, all=%d, confirm=%d, clear=%d, sessions=%d).\n",
            guarded, populated, showsTiming, filtered, spansWorkspaces, confirmsScope, cleared, counted);
        return passed;
    }

    bool verifyStartupRowEditor() {
        auto dialog = GTK_WINDOW(showRowEditor({{"public", "fixture"}, ChangeKind::update, "{}", "{}"},
            {{"payload", "jsonb", true, false}}, {{"payload", "null"}}));
        auto layout = gtk_window_get_child(dialog);
        auto footer = gtk_widget_get_last_child(layout);
        auto stage = gtk_widget_get_last_child(footer);
        auto error = gtk_widget_get_prev_sibling(footer);
        g_signal_emit_by_name(stage, "clicked");
        const bool noOp = pending.empty() &&
            g_str_has_prefix(gtk_label_get_text(GTK_LABEL(error)), "There are no changed");
        auto scroll = gtk_widget_get_prev_sibling(error);
        auto form = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroll));
        if (GTK_IS_VIEWPORT(form)) form = gtk_viewport_get_child(GTK_VIEWPORT(form));
        auto row = gtk_widget_get_last_child(form);
        auto mode = GTK_DROP_DOWN(gtk_widget_get_first_child(row));
        gtk_drop_down_set_selected(mode, 1);
        g_signal_emit_by_name(stage, "clicked");
        const bool staged = pending.size() == 1 && pending.front().textValues && pending.front().textValues->size() == 1 &&
            pending.front().textValues->front().name == "payload" && !pending.front().textValues->front().text;
        pending.clear();
        updateControls();
        return noOp && staged;
    }

    bool verifyStartupStagedInsert() {
        const auto fixture = std::ranges::find_if(relations, [](const Relation& relation) {
            return relation.schema == "public" && relation.name == "row_editor_fixture";
        });
        if (fixture == relations.end() || !pending.empty()) return false;
        const auto table = *fixture;
        const std::unique_ptr<char, decltype(&g_free)> nonce(g_uuid_string_random(), g_free);
        const std::string label = "startup-" + std::string(nonce.get());
        auto tableName = "startup_batch_" + std::string(nonce.get());
        std::erase(tableName, '-');
        const std::string temporaryTable = "public." + tableName;
        const std::string createTable = "CREATE TABLE " + temporaryTable + " (label text PRIMARY KEY)";
        const bool wasWriteEnabled = writeEnabled();
        const bool wasReadOnly = gtk_check_button_get_active(GTK_CHECK_BUTTON(readOnlySQL));
        const auto row = [&] {
            return Database(uri, password).query(
                "SELECT label, display_label, payload FROM public.row_editor_fixture WHERE label = $1", 2, {label});
        };
        const auto waitForRead = [&] {
            const auto deadline = g_get_monotonic_time() + 4 * G_TIME_SPAN_SECOND;
            while (busy && g_get_monotonic_time() < deadline) {
                if (!g_main_context_iteration(nullptr, false)) g_usleep(1000);
            }
            return !busy;
        };
        const auto primaryButton = [](GtkWindow* dialog) {
            return gtk_widget_get_last_child(gtk_widget_get_last_child(gtk_window_get_child(dialog)));
        };
        const auto findDialog = [&](const std::string& title) -> GtkWindow* {
            std::unique_ptr<GList, decltype(&g_list_free)> windows(gtk_window_list_toplevels(), g_list_free);
            for (auto entry = windows.get(); entry; entry = entry->next) {
                auto dialog = GTK_WINDOW(entry->data);
                if (gtk_window_get_transient_for(dialog) == GTK_WINDOW(window) && gtk_widget_get_visible(GTK_WIDGET(dialog)) &&
                    g_strcmp0(gtk_window_get_title(dialog), title.c_str()) == 0) return dialog;
            }
            return nullptr;
        };
        const auto scrollContent = [](GtkWidget* scroller) {
            auto child = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroller));
            return GTK_IS_VIEWPORT(child) ? gtk_viewport_get_child(GTK_VIEWPORT(child)) : child;
        };
        const auto stage = [&](const std::string& qualified) {
            g_signal_emit_by_name(stageInsert, "clicked");
            if (!waitForRead()) return false;
            auto editor = findDialog("Insert · " + qualified);
            if (!editor) return false;
            auto footer = gtk_widget_get_last_child(gtk_window_get_child(editor));
            auto fields = scrollContent(gtk_widget_get_prev_sibling(gtk_widget_get_prev_sibling(footer)));
            GtkWidget* labelRow = nullptr;
            for (auto child = gtk_widget_get_first_child(fields); child; child = gtk_widget_get_next_sibling(child)) {
                if (GTK_IS_LABEL(child) && g_str_has_prefix(gtk_label_get_text(GTK_LABEL(child)), "label · ")) {
                    labelRow = gtk_widget_get_next_sibling(child);
                    break;
                }
            }
            if (!labelRow) return false;
            auto mode = GTK_DROP_DOWN(gtk_widget_get_first_child(labelRow));
            auto input = scrollContent(gtk_widget_get_last_child(labelRow));
            gtk_drop_down_set_selected(mode, 1);
            gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input)), label.c_str(), -1);
            g_signal_emit_by_name(primaryButton(editor), "clicked");
            return !pending.empty() && pending.back().textValues == std::vector<RowFieldValue>{{"label", label}};
        };
        const auto lookupTemporary = [&] {
            return std::ranges::find_if(relations, [&](const Relation& relation) {
                return relation.schema == "public" && relation.name == tableName;
            });
        };
        bool temporaryCreated = false;
        bool submitted = false;
        bool passed = false;
        try {
            const auto exercise = [&] {
                const auto endpoint = Database::connectionFields(uri);
                if (endpoint.host != "127.0.0.1" || endpoint.database != "postgres" || endpoint.port.empty() ||
                    endpoint.sslMode != "disable" || (endpoint.user != "postgres" && endpoint.user != "cowboy")) return false;
                const auto marker = Database(uri, password).query("SELECT marker FROM public.dbcowboy_ci_fixture", 2);
                if (marker.rows != std::vector<std::vector<std::string>>{{"71d11840-fd52-460a-871b-e4134b17c232"}})
                    return false;

                gtk_check_button_set_active(GTK_CHECK_BUTTON(readOnlySQL), true);
                gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), false);
                openRelationshipTable(table);
                if (!waitForRead() || resultRelation != table || gtk_widget_get_sensitive(stageInsert)) return false;
                gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), true);
                if (!gtk_widget_get_sensitive(stageInsert) || !gtk_check_button_get_active(GTK_CHECK_BUTTON(readOnlySQL))) return false;

                if (!stage("public.row_editor_fixture") || pending.size() != 1 || !row().rows.empty()) return false;

                gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), false);
                auto locked = review();
                if (!locked) return false;
                const bool writeDisabled = !gtk_widget_get_sensitive(primaryButton(locked));
                gtk_window_destroy(locked);
                if (!writeDisabled || pending.size() != 1 || !row().rows.empty()) return false;

                gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), true);
                Database::writeBatch(uri, password, {createTable});
                temporaryCreated = true;
                refreshSchema();
                if (!waitForRead() || lookupTemporary() == relations.end()) return false;
                const Relation second = *lookupTemporary();
                openRelationshipTable(second);
                if (!waitForRead() || resultRelation != second || pending.size() != 1 || pending.front().relation != table ||
                    !stage(temporaryTable) || pending.size() != 2 || pending.back().relation != second) return false;
                if (gtk_widget_get_sensitive(refreshTableButton) || canRefreshTableView()) return false;
                g_signal_emit_by_name(relationTabs[static_cast<size_t>(RelationSection::indexes)], "clicked");
                if (!waitForRead() || selectedTableSection() != RelationSection::indexes || inspectedRelation != second ||
                    !gtk_widget_get_sensitive(refreshTableButton)) return false;
                const auto index = tableName + "_idx";
                Database::writeBatch(uri, password, {"CREATE INDEX " + index + " ON " + temporaryTable + " (label)"});
                g_signal_emit_by_name(refreshTableButton, "clicked");
                if (!waitForRead() || !std::ranges::any_of(displayed.rows, [&](const auto& row) {
                        return !row.empty() && (row.front() == index || row.front() == "public." + index);
                    }) || pending.size() != 2 || pending.front().relation != table || pending.back().relation != second ||
                    stagedTargetUnavailable() || !gtk_check_button_get_active(GTK_CHECK_BUTTON(readOnlySQL))) return false;
                g_print("PostgreSQL index refresh preserved its staged batch.\n");
                openRelationshipTable(table);
                if (!waitForRead() || resultRelation != table || pending.size() != 2 || stagedTargetUnavailable()) return false;

                Database::writeBatch(uri, password, {"DROP TABLE " + temporaryTable, createTable});
                refreshSchema();
                if (!waitForRead() || lookupTemporary() == relations.end() || lookupTemporary()->objectId == second.objectId ||
                    resultRelation != table || pending.size() != 2 || !stagedTargetUnavailable()) return false;
                auto staleReview = review();
                if (!staleReview) return false;
                if (gtk_widget_get_sensitive(primaryButton(staleReview))) {
                    gtk_window_destroy(staleReview);
                    return false;
                }
                auto footer = gtk_widget_get_last_child(gtk_window_get_child(staleReview));
                auto changes = scrollContent(gtk_widget_get_prev_sibling(gtk_widget_get_prev_sibling(footer)));
                auto staleRow = gtk_widget_get_next_sibling(gtk_widget_get_first_child(changes));
                g_signal_emit_by_name(gtk_widget_get_last_child(staleRow), "clicked");
                auto confirmation = findDialog("Review changes");
                if (!confirmation) return false;
                auto apply = primaryButton(confirmation);
                if (pending.size() != 1 || pending.front().relation != table || !gtk_widget_get_sensitive(apply) ||
                    g_strcmp0(gtk_button_get_label(GTK_BUTTON(apply)), "Apply 1 change") != 0) {
                    gtk_window_destroy(confirmation);
                    return false;
                }
                submitted = true;
                g_signal_emit_by_name(apply, "clicked");
                if (!waitForRead() || !pending.empty() || !gtk_check_button_get_active(GTK_CHECK_BUTTON(readOnlySQL)) ||
                    !g_str_has_prefix(gtk_label_get_text(GTK_LABEL(status)), "Committed 1 staged changes.")) return false;
                const auto persisted = row();
                const std::unique_ptr<char, decltype(&g_free)> upper(g_ascii_strup(label.c_str(), -1), g_free);
                const auto labelColumn = std::ranges::find(displayed.columns, "label");
                return persisted.rows.size() == 1 && persisted.rows.front()[1] == upper.get() && persisted.isNull(0, 2) &&
                    labelColumn != displayed.columns.end() && std::ranges::any_of(displayed.rows, [&](const auto& values) {
                        return values[labelColumn - displayed.columns.begin()] == label;
                    });
            };
            passed = exercise();
        } catch (const std::exception& error) { g_printerr("Staged insert fixture: %s\n", error.what()); }
        gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), wasWriteEnabled);
        gtk_check_button_set_active(GTK_CHECK_BUTTON(readOnlySQL), wasReadOnly);
        if (temporaryCreated) {
            try { Database::writeBatch(uri, password, {"DROP TABLE IF EXISTS " + temporaryTable}); }
            catch (const std::exception& error) {
                g_printerr("Staged table fixture cleanup: %s\n", error.what());
                passed = false;
            }
        }
        if (submitted) {
            try {
                Database::writeBatch(uri, password, {"DELETE FROM public.row_editor_fixture WHERE label = '" + label + "'"});
                passed = row().rows.empty() && passed;
            } catch (const std::exception& error) {
                g_printerr("Staged insert fixture cleanup: %s\n", error.what());
                passed = false;
            }
        }
        return passed;
    }

    bool verifyStartupMultiDelete() {
        const Relation fixture{"public", "fixture"};
        Result rows;
        rows.columns = {"id", "label"};
        rows.rows = {{"1", "One"}, {"2", "Two"}, {"3", "Three"}};
        rows.primaryKey = {"id"};
        rows.snapshots = {R"({"id":1,"label":"One"})", R"({"id":2,"label":"Two"})", R"({"id":3,"label":"Three"})"};
        gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), false);
        show(std::move(rows), fixture);
        selectedRow = 2;
        auto select = [&](int row) {
            auto scroll = gtk_widget_get_first_child(output);
            auto grid = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroll));
            if (GTK_IS_VIEWPORT(grid)) grid = gtk_viewport_get_child(GTK_VIEWPORT(grid));
            auto check = gtk_grid_get_child_at(GTK_GRID(grid), 0, row);
            if (!GTK_IS_CHECK_BUTTON(check)) return false;
            gtk_check_button_set_active(GTK_CHECK_BUTTON(check), true);
            return true;
        };
        gridOptions.sort = ResultGridOptions::Sort{0, true};
        renderResult();
        if (!select(1) || !select(3) || gtk_widget_get_sensitive(stageDelete) || !gtk_widget_get_sensitive(copyGridSelection)) return false;
        g_signal_emit_by_name(copyGridSelection, "clicked");
        auto provider = gdk_clipboard_get_content(gtk_widget_get_clipboard(window));
        GValue contents = G_VALUE_INIT;
        g_value_init(&contents, G_TYPE_STRING);
        const bool copied = provider && gdk_content_provider_get_value(provider, &contents, nullptr) &&
            g_strcmp0(g_value_get_string(&contents), "id\tlabel\r\n3\tThree\r\n1\tOne") == 0;
        g_value_unset(&contents);
        if (!copied || !pending.empty()) return false;
        gridOptions.sort.reset();
        gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), true);
        if (!checkedRows.empty()) return false;
        if (!select(1) || !select(2)) return false;
        auto changes = deletionsToStage();
        const bool picked = changes.size() == 2 && changes[0].targetKey.front().text == "1" && changes[1].targetKey.front().text == "2";
        if (!picked) return false;
        auto priorUpdate = changes.front();
        priorUpdate.kind = ChangeKind::update;
        priorUpdate.original = "previous snapshot";
        priorUpdate.rowSnapshot = std::vector<RowFieldValue>{{"label", std::nullopt}};
        priorUpdate.textValues = std::vector<RowFieldValue>{{"label", std::string("NULL")}};
        const bool beforeAndAfter = priorUpdate.reviewValues() == "label = SQL NULL → \"NULL\"";
        pending.push_back(priorUpdate);
        gridOptions.search = "Two";
        renderResult();
        changes = deletionsToStage();
        const bool visibleOnly = checkedRows == std::set<size_t>{1} && changes.size() == 1 &&
            changes.front().targetKey.front().text == "2";
        gridOptions.search.clear();
        renderResult();
        if (!select(1) || !select(2)) return false;
        changes = deletionsToStage();
        const bool deduplicated = changes.size() == 1 && changes.front().targetKey.front().text == "2";
        if (!deduplicated) return false;
        auto draft = GTK_WINDOW(showDeletionDraft(std::move(changes)));
        auto footer = gtk_widget_get_last_child(gtk_window_get_child(draft));
        g_signal_emit_by_name(gtk_widget_get_last_child(footer), "clicked");
        const bool staged = pending.size() == 2 && pending.back().targetKey.front().text == "2" && checkedRows.empty() &&
            g_strcmp0(gtk_button_get_label(GTK_BUTTON(reviewButton)), "Review & apply") == 0;
        gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), false);
        const bool batchTools = gtk_widget_get_visible(stagedChangesBar) && gtk_widget_get_sensitive(discardChangesButton) &&
            gtk_widget_get_sensitive(reviewButton) && g_strcmp0(gtk_button_get_label(GTK_BUTTON(reviewButton)), "Review changes") == 0 &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(stagedChangesLabel)), "2 staged changes · 1 update · 1 delete") == 0;
        auto lockedReview = review();
        if (!lockedReview) return false;
        const auto reviewFooter = gtk_widget_get_last_child(gtk_window_get_child(lockedReview));
        const bool batchLocked = !gtk_widget_get_sensitive(gtk_widget_get_last_child(reviewFooter)) && pending.size() == 2;
        gtk_window_destroy(lockedReview);
        auto confirmation = confirmDiscardBatch();
        if (!confirmation) return false;
        auto actions = gtk_widget_get_last_child(gtk_window_get_child(GTK_WINDOW(confirmation)));
        g_signal_emit_by_name(gtk_widget_get_first_child(actions), "clicked");
        const bool cancelled = pending.size() == 2;
        confirmation = confirmDiscardBatch();
        if (!confirmation) return false;
        actions = gtk_widget_get_last_child(gtk_window_get_child(GTK_WINDOW(confirmation)));
        g_signal_emit_by_name(gtk_widget_get_last_child(actions), "clicked");
        const bool discarded = pending.empty() && gtk_widget_get_visible(stagedChangesBar) &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(stagedChangesLabel)), "Enable row edits to stage changes.") == 0;
        auto original = fixture;
        original.objectId = "10001";
        pending.push_back({original, ChangeKind::insert, {}, "{}"});
        Result replacement;
        replacement.rows = {{fixture.schema, fixture.name, fixture.kind, "true", "10002"}};
        fillRelations(replacement);
        show({});
        gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), true);
        updateControls();
        const bool retained = stagedTargetUnavailable() && gtk_widget_get_visible(stagedChangesBar) &&
            gtk_widget_get_sensitive(reviewButton) && gtk_widget_get_sensitive(discardChangesButton) &&
            g_strcmp0(gtk_button_get_label(GTK_BUTTON(reviewButton)), "Review changes") == 0;
        pending.clear();
        gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), false);
        fillRelations({});
        return visibleOnly && staged && beforeAndAfter && batchTools && batchLocked && cancelled && discarded && retained;
    }

    bool verifyStartupWriteGrants() {
        Result data;
        data.columns = {"id"};
        data.rows = {{"1"}};
        data.snapshots = {R"({"id":1})"};
        data.primaryKey = {"id"};
        data.rowEditAccess = RowEditAccess{true, false, true};
        show(data, Relation{"public", "writable"});
        selectedRow = 0;
        gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), true);
        const bool mixed = gtk_widget_get_sensitive(stageInsert) && !gtk_widget_get_sensitive(stageUpdate) &&
            gtk_widget_get_sensitive(stageDelete);
        data.rowEditAccess = RowEditAccess{false, false, false};
        show(data, Relation{"public", "locked"});
        const bool denied = !gtk_widget_get_sensitive(stageInsert) && !gtk_widget_get_sensitive(stageUpdate) &&
            !gtk_widget_get_sensitive(stageDelete) &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(stagedChangesLabel)), "This connection has no staged write access to this table.") == 0;
        data.rowEditAccess = RowEditAccess{true, true, true};
        show(data, Relation{"public", "keyless", "r", false});
        const bool keyless = gtk_widget_get_sensitive(stageInsert) && !gtk_widget_get_sensitive(stageUpdate) &&
            !gtk_widget_get_sensitive(stageDelete) &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(stagedChangesLabel)), "Updates and deletes require a primary key.") == 0;
        show(data, Relation{"public", "view", "v", false});
        const bool view = !gtk_widget_get_sensitive(stageInsert) &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(stagedChangesLabel)), "This relation is read-only in the table browser.") == 0;
        gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), false);
        show({});
        return mixed && denied && keyless && view;
    }

    bool verifyStartupSessionLog() {
        const std::string priorStatus = gtk_label_get_text(GTK_LABEL(status));
        auto priorEvents = std::move(sessionEvents);
        for (int index = 0; index < 202; ++index)
            gtk_label_set_text(GTK_LABEL(status), ("Session example " + std::to_string(index)).c_str());
        gtk_label_set_text(GTK_LABEL(status), "  ");
        gtk_label_set_text(GTK_LABEL(status), "Session example 201");
        const bool bounded = sessionEvents.size() == 200 && sessionEvents.front().message == "Session example 2";
        gtk_label_set_text(GTK_LABEL(status), "Résumé prêt");
        gtk_editable_set_text(GTK_EDITABLE(sessionLogSearch), " RÉSUMÉ ");
        renderSessionLog();
        const auto first = gtk_list_box_get_row_at_index(GTK_LIST_BOX(sessionLogList), 0);
        bool filtered = first && !gtk_list_box_get_row_at_index(GTK_LIST_BOX(sessionLogList), 1) &&
            !gtk_widget_get_visible(sessionLogEmpty);
        if (first) {
            const auto copy = gtk_widget_get_last_child(gtk_list_box_row_get_child(first));
            const auto entry = static_cast<const char*>(g_object_get_data(G_OBJECT(copy), "session-entry"));
            filtered = filtered && entry && g_str_has_suffix(entry, "  Résumé prêt");
        }
        gtk_editable_set_text(GTK_EDITABLE(sessionLogSearch), "unmatched message");
        renderSessionLog();
        const bool empty = gtk_widget_get_visible(sessionLogEmpty) &&
            !gtk_list_box_get_row_at_index(GTK_LIST_BOX(sessionLogList), 0);
        gtk_editable_set_text(GTK_EDITABLE(sessionLogSearch), "");
        gtk_label_set_text(GTK_LABEL(status), priorStatus.c_str());
        sessionEvents = std::move(priorEvents);
        busy = true;
        updateControls();
        const bool clockRunning = operationClock && g_str_has_prefix(gtk_label_get_text(GTK_LABEL(elapsedOperation)), "Running · ");
        operationStarted -= 65 * G_TIME_SPAN_SECOND;
        busy = false;
        updateControls();
        const bool clockStopped = !operationClock && !operationStarted &&
            g_str_has_prefix(gtk_label_get_text(GTK_LABEL(elapsedOperation)), "Last operation · 01:");
        gtk_label_set_text(GTK_LABEL(elapsedOperation), "");
        const bool passed = bounded && filtered && empty && clockRunning && clockStopped;
        if (!passed) g_printerr("Session status strip regression.\n");
        return passed;
    }

    bool verifyStartupWindowPlacement() {
        WindowPlacement restored;
        gtk_window_get_default_size(GTK_WINDOW(window), &restored.width, &restored.height);
        restored.maximized = gtk_window_is_maximized(GTK_WINDOW(window));
        if (restored != startupPlacement) return false;

        constexpr WindowPlacement resized{1040, 690, true};
        auto fixture = GTK_WINDOW(gtk_window_new());
        gtk_window_set_default_size(fixture, resized.width, resized.height);
        gtk_window_maximize(fixture);
        saveWindowPlacement(fixture);
        gtk_window_destroy(fixture);
        return store.windowPlacement() == resized;
    }

    bool verifyStartupAppearance() {
        auto picker = GTK_DROP_DOWN(appearancePicker);
        auto styles = adw_style_manager_get_default();
        auto context = gtk_widget_get_style_context(appearancePicker);
        for (size_t index = 0; index < surveyPalettes.size(); ++index) {
            const auto& palette = surveyPalettes[index];
            const auto choice = static_cast<WorkspaceAppearance>(index + 1);
            gtk_drop_down_set_selected(picker, static_cast<guint>(choice));
            if (appearance != choice || static_cast<bool>(adw_style_manager_get_dark(styles)) != palette.dark)
                return false;
            if (adw_style_manager_get_high_contrast(styles)) {
                GdkRGBA ignored{};
                if (gtk_style_context_lookup_color(context, "survey_paper", &ignored)) return false;
            } else {
                const std::pair<const char*, const char*> expectedTokens[] = {
                    {"survey_paper", palette.paper}, {"survey_header", palette.header}, {"accent_bg_color", palette.accent}
                };
                for (const auto& [token, color] : expectedTokens) {
                    GdkRGBA expected{}, actual{};
                    if (!gdk_rgba_parse(&expected, color) || !gtk_style_context_lookup_color(context, token, &actual) ||
                        !gdk_rgba_equal(&expected, &actual))
                        return false;
                }
            }
        }
        gtk_drop_down_set_selected(picker, static_cast<guint>(WorkspaceAppearance::system));
        return appearance == WorkspaceAppearance::system &&
            adw_style_manager_get_color_scheme(styles) == ADW_COLOR_SCHEME_DEFAULT;
    }

    static bool verifyStartupSQLHighlight() {
        auto buffer = gtk_text_buffer_new(nullptr);
        auto cleanup = std::unique_ptr<GtkTextBuffer, decltype(&g_object_unref)>(buffer, g_object_unref);
        constexpr auto text = "select \"雪🙂\", .5 -- note";
        gtk_text_buffer_set_text(buffer, text, -1);
        SQLHighlighter::attach(buffer, false, false);
        auto tagTable = gtk_text_buffer_get_tag_table(buffer);
        auto hasTag = [&](int offset, const char* name) {
            GtkTextIter iter;
            gtk_text_buffer_get_iter_at_offset(buffer, &iter, offset);
            return gtk_text_iter_has_tag(&iter, gtk_text_tag_table_lookup(tagTable, name));
        };
        const bool painted = hasTag(0, "sql-keyword") && hasTag(9, "sql-identifier") &&
            hasTag(13, "sql-number") && hasTag(16, "sql-comment");
        auto keyword = gtk_text_tag_table_lookup(tagTable, "sql-keyword");
        SQLHighlighter::forBuffer(buffer)->setAppearance(true, true);
        gboolean foreground = TRUE;
        g_object_get(keyword, "foreground-set", &foreground, nullptr);
        GtkTextIter caret;
        gtk_text_buffer_get_iter_at_offset(buffer, &caret, 6);
        gtk_text_buffer_place_cursor(buffer, &caret);
        gtk_text_buffer_set_enable_undo(buffer, true);
        gtk_text_buffer_insert_at_cursor(buffer, " 1", -1);
        SQLHighlighter::forBuffer(buffer)->highlight();
        gtk_text_buffer_get_iter_at_mark(buffer, &caret, gtk_text_buffer_get_insert(buffer));
        const bool edited = gtk_text_iter_get_offset(&caret) == 8 &&
            editorContents(buffer) == "select 1 \"雪🙂\", .5 -- note" && gtk_text_buffer_get_can_undo(buffer);
        if (gtk_text_buffer_get_can_undo(buffer)) gtk_text_buffer_undo(buffer);
        return painted && !foreground && edited && editorContents(buffer) == text;
    }

    bool verifyStartupObjectExplorer() {
        Result fixture;
        fixture.rows = {{"public", "routes", "r", "true", "10001"}, {"public", "shipments", "r", "true", "10002"},
            {"routes.archive", "shipments", "r", "true", "10003"}};
        fillRelations(fixture);
        const auto first = gtk_list_box_get_row_at_index(GTK_LIST_BOX(objects), 0);
        const auto second = gtk_list_box_get_row_at_index(GTK_LIST_BOX(objects), 1);
        const auto third = gtk_list_box_get_row_at_index(GTK_LIST_BOX(objects), 2);
        gtk_list_box_invalidate_headers(GTK_LIST_BOX(objects));
        const auto firstHeader = gtk_list_box_row_get_header(first);
        const auto thirdHeader = gtk_list_box_row_get_header(third);
        const bool grouped = GTK_IS_LABEL(firstHeader) && GTK_IS_LABEL(thirdHeader) &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(firstHeader)), "public") == 0 &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(thirdHeader)), "routes.archive") == 0 &&
            !gtk_list_box_row_get_header(second);
        gtk_editable_set_text(GTK_EDITABLE(explorerSearch), "routes.archive.shipments");
        gtk_list_box_invalidate_filter(GTK_LIST_BOX(objects));
        const bool filtered = !gtk_widget_get_child_visible(GTK_WIDGET(first)) && !gtk_widget_get_child_visible(GTK_WIDGET(second)) &&
            gtk_widget_get_child_visible(GTK_WIDGET(third));
        restoringRelationSelection = true;
        gtk_list_box_select_row(GTK_LIST_BOX(objects), third);
        restoringRelationSelection = false;
        const bool hidden = handleTableShortcut(GDK_KEY_0, GDK_ALT_MASK) && !gtk_widget_get_visible(objectExplorer);
        g_signal_emit_by_name(explorerToggle, "clicked");
        const bool restored = gtk_widget_get_visible(objectExplorer) && selection == 2 &&
            gtk_list_box_get_selected_row(GTK_LIST_BOX(objects)) == third &&
            g_strcmp0(gtk_editable_get_text(GTK_EDITABLE(explorerSearch)), "routes.archive.shipments") == 0;
        gtk_editable_set_text(GTK_EDITABLE(explorerSearch), "");
        fillRelations({});
        return grouped && filtered && hidden && restored;
    }

    static bool verifyStartupRelationalGrid() {
        Result result;
        result.columns = {"id", "note"};
        result.rows = {{"10", "NULL"}, {"2", "NULL"}, {"3", "Depot"}};
        result.nullColumns = {{false, false}, {false, true}, {false, false}};
        ResultGridOptions options;
        std::unique_ptr<GtkWidget, decltype(&g_object_unref)> root(
            GTK_WIDGET(g_object_ref_sink(relationalGrid(result, &options))), g_object_unref);
        auto searchBar = gtk_widget_get_first_child(root.get());
        auto columnBar = gtk_widget_get_next_sibling(searchBar);
        auto picker = gtk_widget_get_first_child(columnBar);
        auto filter = gtk_widget_get_next_sibling(picker);
        auto scroll = gtk_widget_get_last_child(root.get());
        auto table = GTK_COLUMN_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroll)));
        auto selection = gtk_column_view_get_model(table);
        auto rows = G_LIST_MODEL(selection);
        auto copy = gtk_widget_get_prev_sibling(gtk_widget_get_last_child(searchBar));
        if (gtk_widget_get_sensitive(copy)) return false;
        if (!gtk_widget_activate_action(GTK_WIDGET(table), "result-cell.filter", "(tt)", guint64{1}, guint64{1}) ||
            gtk_drop_down_get_selected(GTK_DROP_DOWN(picker)) != 1 || g_strcmp0(gtk_editable_get_text(GTK_EDITABLE(filter)), "@NULL") != 0)
            return false;
        auto visible = options.projected(result);
        if (g_list_model_get_n_items(rows) != 1 || visible.rows != std::vector<std::vector<std::string>>{{"2", "NULL"}} ||
            !visible.isNull(0, 1) || visible.json().find("null") == std::string::npos) return false;
        if (!gtk_widget_activate_action(GTK_WIDGET(table), "result-cell.filter", "(tt)", guint64{0}, guint64{1}) ||
            g_strcmp0(gtk_editable_get_text(GTK_EDITABLE(filter)), "=NULL") != 0) return false;
        visible = options.projected(result);
        if (g_list_model_get_n_items(rows) != 1 || visible.rows.front().front() != "10" || visible.isNull(0, 1)) return false;
        g_signal_emit_by_name(gtk_widget_get_last_child(searchBar), "clicked");
        gtk_drop_down_set_selected(GTK_DROP_DOWN(picker), 0);
        g_signal_emit_by_name(gtk_widget_get_last_child(columnBar), "clicked");
        visible = options.projected(result);
        if (g_list_model_get_n_items(rows) != 3 || visible.rows.front().front() != "10" ||
            visible.rows.back().front() != "2") return false;
        gtk_selection_model_select_item(selection, 0, false);
        gtk_selection_model_select_item(selection, 2, false);
        if (!gtk_widget_get_sensitive(copy)) return false;
        const auto clipboardEquals = [&](const char* expected) {
            g_signal_emit_by_name(copy, "clicked");
            auto provider = gdk_clipboard_get_content(gtk_widget_get_clipboard(copy));
            GValue value = G_VALUE_INIT;
            g_value_init(&value, G_TYPE_STRING);
            const bool matched = provider && gdk_content_provider_get_value(provider, &value, nullptr) &&
                g_strcmp0(g_value_get_string(&value), expected) == 0;
            g_value_unset(&value);
            return matched;
        };
        if (!clipboardEquals("id\tnote\r\n10\tNULL\r\n2\tNULL")) return false;
        gtk_drop_down_set_selected(GTK_DROP_DOWN(picker), 1);
        gtk_editable_set_text(GTK_EDITABLE(filter), "@NULL");
        return gtk_widget_get_sensitive(copy) && gtk_selection_model_is_selected(selection, 0) &&
            clipboardEquals("id\tnote\r\n2\tNULL");
    }

    void activateStartupCommand(const char* name) {
        auto palette = GTK_WINDOW(openCommands());
        auto search = gtk_widget_get_first_child(gtk_window_get_child(palette));
        gtk_editable_set_text(GTK_EDITABLE(search), name);
        g_signal_emit_by_name(search, "activate");
    }

    bool verifyStartupDocumentCommands() {
        constexpr auto text = "SELECT '雪🙂';\r\n";
        const auto priorHistory = history.size();
        openSQLDraft("Fixture.sql", decodeSQLFile(std::string("\xEF\xBB\xBF") + text));
        if (queryTabs.back().title != "Fixture" || editorContents(queryTabs.back().editor) != text || history.size() != priorHistory) return false;
        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(queryTabs.back().editor));
        GtkTextIter end;
        gtk_text_buffer_get_end_iter(buffer, &end);
        gtk_text_buffer_place_cursor(buffer, &end);
        if (!g_str_has_prefix(gtk_label_get_text(GTK_LABEL(queryCaret)), "Ln 2, Col 1")) return false;
        constexpr auto toFormat = "select '雪🙂';\r\nselect 2;";
        gtk_text_buffer_set_text(buffer, toFormat, -1);
        GtkTextIter start;
        gtk_text_buffer_get_start_iter(buffer, &start);
        gtk_text_buffer_get_iter_at_offset(buffer, &end, 12);
        gtk_text_buffer_select_range(buffer, &end, &start);
        switchHome(true);
        activateStartupCommand("format sql");
        if (gtk_stack_get_visible_child(GTK_STACK(mainPages)) == homePage ||
            editorContents(buffer) != "SELECT '雪🙂';\r\nselect 2;" ||
            !gtk_text_buffer_get_selection_bounds(buffer, &start, &end)) return false;
        indentSQL(buffer);
        if (editorContents(buffer) != "    \r\nselect 2;" || !gtk_text_buffer_get_can_undo(buffer)) return false;
        gtk_text_buffer_undo(buffer);
        if (editorContents(buffer) != "SELECT '雪🙂';\r\nselect 2;") return false;
        auto document = editorContents(buffer);
        auto diagnose = sqlDiagnostic(queryTabs.back().editor, document, SQLLanguage::statementRanges(document), 4);
        PostgresStatementError failure("fixture", 14);
        failure.statement = 1;
        diagnose(failure);
        if (!gtk_text_buffer_get_selection_bounds(buffer, &start, &end) || gtk_text_iter_get_char(&start) != '2') return false;

        Result rows;
        rows.columns = {"label", "label", "label_2"};
        rows.rows = {{"雪", "NULL", "NULL"}};
        rows.nullColumns = {{false, true, false}};
        show(std::move(rows));
        selectedRow = 0;
        updateControls();
        g_signal_emit_by_name(copyQueryRow, "clicked");
        auto provider = gdk_clipboard_get_content(gtk_widget_get_clipboard(window));
        GValue value = G_VALUE_INIT;
        g_value_init(&value, G_TYPE_STRING);
        const bool copied = provider && gdk_content_provider_get_value(provider, &value, nullptr) &&
            g_strcmp0(g_value_get_string(&value), displayed.json(0).c_str()) == 0;
        g_value_unset(&value);
        return copied;
    }

    void verifyStartupRelationRestore() {
        const char* fixture = g_getenv("DBCOWBOY_TEST_URL");
        if (!startupPassed || !fixture || !*fixture) {
            g_application_quit(G_APPLICATION(app));
            return;
        }
        activeProfile = "a2b56b06-2188-4c1c-943f-a461ceb86855";
        uri = fixture;
        clearResults();
        lastRelation = RelationBookmark{"routes.archive", "route.zone", RelationSection::columns};
        gtk_editable_set_text(GTK_EDITABLE(explorerSearch), "old-filter");
        const auto bookmark = lastRelation;
        setInstalledExtensions({});
        lastOutput = WorkspaceOutput::vectorLab;
        resumeWorkspaceOutput();
        const auto tab = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        if (busy || tab < 0 || displayedQueryEditor != queryTabs[tab].editor || lastRelation != bookmark || inspectedRelation ||
            lastOutput != WorkspaceOutput::vectorLab ||
            !g_str_has_prefix(gtk_label_get_text(GTK_LABEL(status)), "Vector Lab is unavailable")) {
            startupPassed = false;
            g_printerr("The unavailable Vector Lab destination did not fall back to SQL.\n");
            g_application_quit(G_APPLICATION(app));
            return;
        }
        lastOutput = WorkspaceOutput::activity;
        resumeWorkspaceOutput();
        struct RestoreCheck {
            enum class Phase { activity, vectorLab, table, overview, missing, history, cancellation };
            Workspace* workspace;
            gint64 deadline;
            Phase phase = Phase::activity;
            size_t historyCount{};
        };
        auto check = new RestoreCheck{this, g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND};
        g_timeout_add_full(G_PRIORITY_DEFAULT, 25, +[](gpointer data) -> gboolean {
            auto& check = *static_cast<RestoreCheck*>(data);
            auto self = check.workspace;
            if (self->busy && g_get_monotonic_time() < check.deadline) return G_SOURCE_CONTINUE;
            if (self->busy) {
                self->startupPassed = false;
            } else if (check.phase == RestoreCheck::Phase::activity || check.phase == RestoreCheck::Phase::vectorLab) {
                const bool activity = check.phase == RestoreCheck::Phase::activity;
                const char* title = activity ? "Activity" : "Vector Lab";
                std::unique_ptr<GList, decltype(&g_list_free)> windows(gtk_window_list_toplevels(), g_list_free);
                self->startupPassed = false;
                for (auto node = windows.get(); node; node = node->next) {
                    auto modal = GTK_WINDOW(node->data);
                    if (gtk_window_get_transient_for(modal) != GTK_WINDOW(self->window) || !gtk_widget_get_visible(GTK_WIDGET(modal)) ||
                        g_strcmp0(gtk_window_get_title(modal), title) != 0) continue;
                    self->startupPassed = true;
                    gtk_window_destroy(modal);
                    break;
                }
                if (self->startupPassed) {
                    if (activity && g_strcmp0(g_getenv("DBCOWBOY_TEST_VECTOR"), "1") == 0) {
                        self->setInstalledExtensions({"vector"});
                        self->lastOutput = WorkspaceOutput::vectorLab;
                        check.phase = RestoreCheck::Phase::vectorLab;
                    } else {
                        self->lastOutput = WorkspaceOutput::table;
                        check.phase = RestoreCheck::Phase::table;
                    }
                    self->resumeWorkspaceOutput();
                    return G_SOURCE_CONTINUE;
                }
            } else if (check.phase == RestoreCheck::Phase::table) {
                self->startupPassed = self->selection >= 0 && self->relations[self->selection].schema == "routes.archive" &&
                    self->relations[self->selection].name == "route.zone" && !self->resultRelation &&
                    self->displayed.rows.size() == 2 && self->displayed.rows.front().front() == "a" &&
                    g_str_has_suffix(gtk_label_get_text(GTK_LABEL(self->title)), " · Columns") &&
                    gtk_check_button_get_active(GTK_CHECK_BUTTON(self->readOnlySQL));
                if (self->startupPassed) {
                    check.phase = RestoreCheck::Phase::overview;
                    self->switchHome(true);
                    self->activateStartupCommand("table overview");
                    return G_SOURCE_CONTINUE;
                }
            } else if (check.phase == RestoreCheck::Phase::overview) {
                self->startupPassed = gtk_stack_get_visible_child(GTK_STACK(self->mainPages)) != self->homePage &&
                    self->selectedTableSection() == RelationSection::overview &&
                    g_str_has_suffix(gtk_label_get_text(GTK_LABEL(self->title)), " · Overview") &&
                    !self->displayed.rows.empty();
                if (self->startupPassed) {
                    check.phase = RestoreCheck::Phase::missing;
                    self->clearResults();
                    self->lastRelation = RelationBookmark{"routes.archive", "missing.route.zone", RelationSection::indexes};
                    self->resumeLastRelation();
                    return G_SOURCE_CONTINUE;
                }
            } else if (check.phase == RestoreCheck::Phase::missing) {
                self->startupPassed = self->selection == -1 && self->displayed.rows.empty() &&
                    g_str_has_prefix(gtk_label_get_text(GTK_LABEL(self->status)), "Previous table unavailable.");
                if (self->startupPassed) {
                    check.phase = RestoreCheck::Phase::history;
                    auto editor = self->queryTabs.back().editor;
                    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)), "SELECT 73 AS timing_fixture", -1);
                    self->query(false, true);
                    return G_SOURCE_CONTINUE;
                }
            } else if (check.phase == RestoreCheck::Phase::history) {
                self->startupPassed = !self->history.empty() && self->history.front().sql == "SELECT 73 AS timing_fixture" &&
                    self->history.front().rows == 1 && self->history.front().elapsedMilliseconds.has_value();
                if (self->startupPassed) {
                    check.phase = RestoreCheck::Phase::cancellation;
                    check.historyCount = self->history.size();
                    auto editor = self->queryTabs.back().editor;
                    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)), "SELECT pg_catalog.pg_sleep(8)", -1);
                    self->query(false, true);
                    self->startupPassed = self->busy && gtk_widget_get_visible(self->cancelSQLButton);
                    if (self->startupPassed) {
                        g_signal_emit_by_name(self->cancelSQLButton, "clicked");
                        return G_SOURCE_CONTINUE;
                    }
                }
            } else {
                self->startupPassed = self->history.size() == check.historyCount &&
                    !self->sqlCancellation && !gtk_widget_get_visible(self->cancelSQLButton) &&
                    g_str_has_prefix(gtk_label_get_text(GTK_LABEL(self->status)), "SQL run cancelled.");
                if (self->startupPassed) {
                    self->verifyStartupSaveAndConnect(g_getenv("DBCOWBOY_TEST_URL"));
                    return G_SOURCE_REMOVE;
                }
            }
            if (!self->startupPassed)
                g_printerr("Relation restore fixture stopped at phase %d: %s\n", static_cast<int>(check.phase),
                    gtk_label_get_text(GTK_LABEL(self->status)));
            g_application_quit(G_APPLICATION(self->app));
            return G_SOURCE_REMOVE;
        }, check, +[](gpointer data) { delete static_cast<RestoreCheck*>(data); });
    }

    void verifyStartupSaveAndConnect(const char* fixture) {
        const auto path = std::unique_ptr<char, decltype(&g_free)>(g_dir_make_tmp("dbcowboy-connect-check-XXXXXX", nullptr), g_free);
        if (!path || !fixture) {
            startupPassed = false;
            g_application_quit(G_APPLICATION(app));
            return;
        }
        store = WorkspaceStore(path.get());
        profileStoreReady = true;
        profiles.clear();
        while (g_list_model_get_n_items(G_LIST_MODEL(profileNames())) > 1) gtk_string_list_remove(profileNames(), 1);
        auto modal = GTK_WINDOW(showConnectionEditor());
        if (!modal) {
            startupPassed = false;
            g_application_quit(G_APPLICATION(app));
            return;
        }
        auto body = gtk_window_get_child(modal);
        auto fields = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(gtk_widget_get_first_child(body)));
        if (GTK_IS_VIEWPORT(fields)) fields = gtk_viewport_get_child(GTK_VIEWPORT(fields));
        auto transfer = gtk_expander_get_child(GTK_EXPANDER(gtk_grid_get_child_at(GTK_GRID(fields), 0, 13)));
        auto source = gtk_widget_get_first_child(transfer);
        gtk_editable_set_text(GTK_EDITABLE(source), fixture);
        g_signal_emit_by_name(gtk_widget_get_next_sibling(source), "clicked");
        gtk_drop_down_set_selected(GTK_DROP_DOWN(gtk_grid_get_child_at(GTK_GRID(fields), 1, 6)),
            static_cast<guint>(ProfilePasswordPolicy::session));
        gtk_drop_down_set_selected(GTK_DROP_DOWN(gtk_grid_get_child_at(GTK_GRID(fields), 1, 14)), 1);
        auto footer = gtk_widget_get_last_child(body);
        auto test = gtk_widget_get_first_child(footer);
        auto close = gtk_widget_get_next_sibling(test);
        struct Check {
            enum class Phase { cancel, failure, openFailure, test, connect, reconnect, rejectedPassword, retriedPassword,
                               insights, table, committedRefreshCancelled, reopenAfterCommit,
                               refreshAdded, inspectAdded, refreshView, refreshDropped,
                               routes, extensionView, extensionDropped, vectorHealth, vectorLabels, vectorRelabeled, vectorColored,
                               vectorPasted, vectorRanked, vectorRankedRestored, vectorSearchView, vectorRankedInView,
                               pipelineSample, pipelineMissing, pipelineExplore };
            Workspace* workspace;
            std::string path, address;
            GtkWindow* modal;
            gint64 deadline;
            GtkEditable *database, *password;
            std::string databaseName, credential;
            Phase phase = Phase::cancel;
            std::string table;
            GtkWindow* vectorLab{};
            gulong cancelRefreshSignal{};
            guint searchView = 1;
        };
        auto database = GTK_EDITABLE(gtk_grid_get_child_at(GTK_GRID(fields), 1, 3));
        auto password = GTK_EDITABLE(gtk_grid_get_child_at(GTK_GRID(fields), 1, 5));
        auto check = new Check{this, path.get(), Database::savedAddress(fixture), GTK_WINDOW(g_object_ref(modal)),
            g_get_monotonic_time() + 9 * G_TIME_SPAN_SECOND, database, password,
            gtk_editable_get_text(database), gtk_editable_get_text(password)};
        g_signal_emit_by_name(test, "clicked");
        g_signal_emit_by_name(close, "clicked");
        g_timeout_add_full(G_PRIORITY_DEFAULT, 25, +[](gpointer data) -> gboolean {
            auto& check = *static_cast<Check*>(data);
            const auto self = check.workspace;
            constexpr auto fixtureTable = "dbcowboy_external_refresh_fixture";
            const auto freshTable = [&] {
                return std::ranges::find_if(self->relations, [&](const auto& relation) {
                    return relation.schema == "public" && relation.name == fixtureTable;
                });
            };
            self->startupPassed = false;
            if (g_get_monotonic_time() < check.deadline) {
                switch (check.phase) {
                    case Check::Phase::cancel:
                    case Check::Phase::failure:
                    case Check::Phase::openFailure:
                    case Check::Phase::test: {
                        auto body = gtk_window_get_child(check.modal);
                        auto footer = gtk_widget_get_last_child(body);
                        auto test = gtk_widget_get_first_child(footer);
                        if (!gtk_widget_get_sensitive(test)) return G_SOURCE_CONTINUE;
                        auto feedback = gtk_widget_get_prev_sibling(footer);
                        auto details = gtk_widget_get_last_child(feedback);
                        const char* report = gtk_label_get_text(GTK_LABEL(gtk_widget_get_first_child(feedback)));
                        if (check.phase == Check::Phase::cancel && g_strcmp0(report, "Connection test cancelled.") == 0) {
                            check.phase = Check::Phase::failure;
                            gtk_editable_set_text(check.database, "dbcowboy_missing_probe_fixture");
                            if (*gtk_editable_get_text(check.password)) break;
                            gtk_editable_set_text(check.password, check.credential.c_str());
                            g_signal_emit_by_name(test, "clicked");
                            return G_SOURCE_CONTINUE;
                        }
                        if ((check.phase == Check::Phase::failure || check.phase == Check::Phase::openFailure) &&
                            g_str_has_prefix(report, "Could not open the database") &&
                            gtk_widget_get_visible(details) && !gtk_expander_get_expanded(GTK_EXPANDER(details))) {
                            auto technical = gtk_expander_get_child(GTK_EXPANDER(details));
                            auto scroll = gtk_widget_get_first_child(technical);
                            auto copyTechnical = gtk_widget_get_last_child(technical);
                            auto text = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroll));
                            if (GTK_IS_VIEWPORT(text)) text = gtk_viewport_get_child(GTK_VIEWPORT(text));
                            if (!GTK_IS_LABEL(text) || !g_strstr_len(gtk_label_get_text(GTK_LABEL(text)), -1, "dbcowboy_missing_probe_fixture")) break;
                            auto diagnosisActions = gtk_widget_get_prev_sibling(details);
                            auto edit = gtk_widget_get_first_child(diagnosisActions);
                            auto copy = gtk_widget_get_next_sibling(edit);
                            if (!gtk_widget_get_visible(copy)) break;
                            const auto copied = [&](GtkWidget* button, const std::string& expected) {
                                g_signal_emit_by_name(button, "clicked");
                                auto provider = gdk_clipboard_get_content(gtk_widget_get_clipboard(GTK_WIDGET(check.modal)));
                                GValue contents = G_VALUE_INIT;
                                g_value_init(&contents, G_TYPE_STRING);
                                const bool matches = provider && gdk_content_provider_get_value(provider, &contents, nullptr) &&
                                    g_strcmp0(g_value_get_string(&contents), expected.c_str()) == 0;
                                g_value_unset(&contents);
                                return matches;
                            };
                            if (g_strstr_len(report, -1, "dbcowboy_missing_probe_fixture") || !copied(copy, report)) break;
                            gtk_expander_set_expanded(GTK_EXPANDER(details), true);
                            if (!copied(copyTechnical, std::string(report) + "\n\n" + gtk_label_get_text(GTK_LABEL(text)))) break;
                            g_signal_emit_by_name(edit, "clicked");
                            auto focus = gtk_window_get_focus(check.modal);
                            auto database = GTK_WIDGET(check.database);
                            if (!focus || (focus != database && !gtk_widget_is_ancestor(focus, database))) break;
                            if (check.phase == Check::Phase::failure) {
                                check.phase = Check::Phase::openFailure;
                                g_signal_emit_by_name(gtk_widget_get_last_child(footer), "clicked");
                                return G_SOURCE_CONTINUE;
                            }
                            if (!self->profiles.empty()) break;
                            check.phase = Check::Phase::test;
                            gtk_editable_set_text(check.database, check.databaseName.c_str());
                            if (gtk_widget_get_visible(copy) || gtk_widget_get_visible(details) ||
                                *gtk_label_get_text(GTK_LABEL(gtk_widget_get_first_child(feedback))) ||
                                *gtk_editable_get_text(check.password)) break;
                            gtk_editable_set_text(check.password, check.credential.c_str());
                            g_signal_emit_by_name(test, "clicked");
                            return G_SOURCE_CONTINUE;
                        }
                        if (check.phase == Check::Phase::test && g_str_has_prefix(report, "Connected as ") &&
                            !gtk_widget_get_visible(details)) {
                            check.phase = Check::Phase::connect;
                            g_signal_emit_by_name(gtk_widget_get_last_child(footer), "clicked");
                            return G_SOURCE_CONTINUE;
                        }
                        g_printerr("Connection editor test reported: %s\n", report);
                        break;
                    }
                    case Check::Phase::connect: {
                        if (gtk_widget_get_visible(GTK_WIDGET(check.modal))) return G_SOURCE_CONTINUE;
                        try {
                            const auto profiles = self->store.profiles();
                            if (profiles.size() == 1 && profiles.front().id == self->activeProfile &&
                                profiles.front().address == check.address && profiles.front().passwordPolicy() == ProfilePasswordPolicy::session &&
                                profiles.front().lastConnected > 0 && self->sourceUri == check.address && !self->relations.empty() &&
                                self->writeEnabled() && !gtk_check_button_get_active(GTK_CHECK_BUTTON(self->readOnlySQL))) {
                                self->disconnect();
                                check.phase = Check::Phase::reconnect;
                                self->prepareSavedConnection(profiles.front().id);
                                return G_SOURCE_CONTINUE;
                            }
                        } catch (const std::exception&) {}
                        break;
                    }
                    case Check::Phase::reconnect: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        if (self->uri.empty() || self->sourceUri != check.address || self->password.empty() ||
                            *gtk_editable_get_text(GTK_EDITABLE(self->passwordEntry)) != '\0') break;
                        check.phase = Check::Phase::rejectedPassword;
                        gtk_editable_set_text(GTK_EDITABLE(self->passwordEntry), "intentionally-invalid-fixture-password");
                        self->open();
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::rejectedPassword: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto id = self->activeProfile;
                        const auto failure = self->connectionFailures.find(id);
                        if (self->sourceUri != check.address || failure == self->connectionFailures.end() ||
                            !failure->second.starts_with("Could not sign in to PostgreSQL") ||
                            !g_str_has_suffix(gtk_label_get_text(GTK_LABEL(self->status)), "The active PostgreSQL session is still open.")) break;
                        self->prepareSavedConnection(id, true);
                        if (self->busy || *gtk_editable_get_text(GTK_EDITABLE(self->passwordEntry))) break;
                        self->open();
                        if (self->busy || g_strcmp0(gtk_label_get_text(GTK_LABEL(self->status)), "Enter a password to retry this connection.") != 0) break;
                        gtk_editable_set_text(GTK_EDITABLE(self->passwordEntry), self->password.c_str());
                        check.phase = Check::Phase::retriedPassword;
                        self->open();
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::retriedPassword: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        if (self->sourceUri != check.address || self->connectionFailures.contains(self->activeProfile) ||
                            self->retryPassword.contains(self->activeProfile)) break;
                        if (!self->verifyStartupStagedInsert()) {
                            g_printerr("PostgreSQL two-table staged batch regression.\n");
                            break;
                        }
                        g_print("PostgreSQL two-table staged batch and independent read-only controls passed.\n");
                        self->switchHome(true);
                        check.phase = Check::Phase::insights;
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::insights: {
                        if (!gtk_widget_get_visible(self->homeInsights)) return G_SOURCE_CONTINUE;
                        auto largest = gtk_widget_get_first_child(self->homeInsights);
                        auto idle = gtk_widget_get_next_sibling(largest);
                        auto extensions = gtk_widget_get_next_sibling(idle);
                        auto open = gtk_widget_get_next_sibling(gtk_widget_get_first_child(largest));
                        if (GTK_IS_BUTTON(open) && gtk_widget_get_sensitive(open) &&
                            g_strcmp0(gtk_label_get_text(GTK_LABEL(gtk_widget_get_first_child(extensions))), "Installed extensions") == 0) {
                            check.table = gtk_button_get_label(GTK_BUTTON(open));
                            check.phase = Check::Phase::table;
                            g_signal_emit_by_name(open, "clicked");
                            if (self->busy && gtk_widget_get_visible(self->cancelSQLButton) &&
                                g_strcmp0(gtk_button_get_label(GTK_BUTTON(self->cancelSQLButton)), "Cancel read") == 0)
                                return G_SOURCE_CONTINUE;
                        }
                        break;
                    }
                    case Check::Phase::table: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const bool opened = self->resultRelation && self->tablePage == 0 &&
                            self->resultRelation->schema + "." + self->resultRelation->name == check.table &&
                            gtk_stack_get_visible_child(GTK_STACK(self->mainPages)) != self->homePage;
                        if (!opened) break;
                        const auto current = *self->resultRelation;
                        const auto rows = self->displayed.rows;
                        self->pending.push_back({current, ChangeKind::insert, "", "{}"});
                        self->switchHome(true);
                        auto library = GTK_WINDOW(self->showConnections());
                        auto pane = GTK_PANED(gtk_widget_get_last_child(gtk_window_get_child(library)));
                        auto details = gtk_paned_get_end_child(pane);
                        auto actions = gtk_widget_get_prev_sibling(gtk_widget_get_last_child(details));
                        auto open = gtk_widget_get_prev_sibling(gtk_widget_get_last_child(actions));
                        const bool canOpen = gtk_widget_get_sensitive(open) &&
                            g_strcmp0(gtk_button_get_label(GTK_BUTTON(open)), "Open workspace") == 0;
                        if (canOpen) g_signal_emit_by_name(open, "clicked");
                        else gtk_window_destroy(library);
                        const bool keptSession = canOpen && !self->busy && self->pending.size() == 1 &&
                            self->resultRelation == current && self->displayed.rows == rows &&
                            gtk_stack_get_visible_child(GTK_STACK(self->mainPages)) != self->homePage;
                        bool restoredActivity = false;
                        if (keptSession) {
                            self->lastOutput = WorkspaceOutput::activity;
                            self->prepareSavedConnection(self->activeProfile);
                            std::unique_ptr<GList, decltype(&g_list_free)> windows(gtk_window_list_toplevels(), g_list_free);
                            for (auto node = windows.get(); node; node = node->next) {
                                auto modal = GTK_WINDOW(node->data);
                                if (gtk_window_get_transient_for(modal) != GTK_WINDOW(self->window) ||
                                    !gtk_widget_get_visible(GTK_WIDGET(modal)) || g_strcmp0(gtk_window_get_title(modal), "Activity") != 0) continue;
                                restoredActivity = !self->busy && self->pending.size() == 1 && self->resultRelation == current &&
                                    self->displayed.rows == rows && self->lastOutput == WorkspaceOutput::activity;
                                gtk_window_destroy(modal);
                                break;
                            }
                            self->lastOutput = WorkspaceOutput::table;
                        }
                        self->pending.clear();
                        if (!keptSession || !restoredActivity) break;
                        check.phase = Check::Phase::committedRefreshCancelled;
                        check.cancelRefreshSignal = g_signal_connect(self->cancelSQLButton, "notify::label",
                            G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
                                const auto& workspace = *static_cast<Workspace*>(data);
                                if (workspace.sqlCancellation && workspace.sqlCancellation->kind == SQLCancellation::Kind::read)
                                    workspace.sqlCancellation->request();
                            }), self);
                        gtk_check_button_set_active(GTK_CHECK_BUTTON(self->readOnlySQL), false);
                        const auto ddl = std::string("CREATE TABLE public.") + fixtureTable + " (id integer primary key)";
                        const auto query = std::string("SELECT 37 AS committed_marker");
                        self->runReviewedSQL(gtk_notebook_get_current_page(GTK_NOTEBOOK(self->notebook)), ddl + "; " + query, {ddl, query}, {});
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::committedRefreshCancelled: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        g_signal_handler_disconnect(self->cancelSQLButton, check.cancelRefreshSignal);
                        check.cancelRefreshSignal = 0;
                        gtk_check_button_set_active(GTK_CHECK_BUTTON(self->readOnlySQL), true);
                        const auto status = gtk_label_get_text(GTK_LABEL(self->status));
                        if (!g_str_has_prefix(status, "Committed 2 statements.") ||
                            !g_str_has_suffix(status, "PostgreSQL read cancelled.") || freshTable() != self->relations.end() ||
                            self->displayed.rows.size() != 1 || self->displayed.rows.front().front() != "37") break;
                        check.phase = Check::Phase::reopenAfterCommit;
                        self->refreshTableView();
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::reopenAfterCommit:
                        if (self->busy) return G_SOURCE_CONTINUE;
                        if (!self->resultRelation) break;
                        check.phase = Check::Phase::refreshAdded;
                        g_signal_emit_by_name(self->refreshSchemaButton, "clicked");
                        if (self->busy && self->sqlCancellation && self->sqlCancellation->kind == SQLCancellation::Kind::read)
                            return G_SOURCE_CONTINUE;
                        break;
                    case Check::Phase::refreshAdded: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        auto added = freshTable();
                        if (added == self->relations.end() || !self->resultRelation || self->selection < 0 ||
                            self->relations[self->selection] != *self->resultRelation) break;
                        check.phase = Check::Phase::inspectAdded;
                        self->restoringRelationSelection = true;
                        gtk_list_box_select_row(GTK_LIST_BOX(self->objects),
                            gtk_list_box_get_row_at_index(GTK_LIST_BOX(self->objects), added - self->relations.begin()));
                        self->restoringRelationSelection = false;
                        if (!self->handleTableShortcut(GDK_KEY_2, GDK_ALT_MASK)) break;
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::inspectAdded:
                        if (self->busy) return G_SOURCE_CONTINUE;
                        if (self->resultRelation || !self->inspectedRelation || self->inspectedRelation->name != fixtureTable ||
                            self->displayed.rows.size() != 1 || !gtk_widget_get_sensitive(self->refreshTableButton)) break;
                        try {
                            Database::writeBatch(self->uri, self->password,
                                {std::string("ALTER TABLE public.") + fixtureTable + " ADD COLUMN refresh_probe text"});
                        } catch (const std::exception& error) { g_printerr("Table refresh fixture: %s\n", error.what()); break; }
                        check.phase = Check::Phase::refreshView;
                        self->switchHome(true);
                        g_signal_emit_by_name(self->refreshTableButton, "clicked");
                        return G_SOURCE_CONTINUE;
                    case Check::Phase::refreshView:
                        if (self->busy) return G_SOURCE_CONTINUE;
                        if (gtk_stack_get_visible_child(GTK_STACK(self->mainPages)) == self->homePage ||
                            self->selectedTableSection() != RelationSection::columns || self->displayed.rows.size() != 2 ||
                            self->displayed.rows[1][0] != "refresh_probe") break;
                        try {
                            Database::writeBatch(self->uri, self->password, {std::string("DROP TABLE public.") + fixtureTable});
                        } catch (const std::exception& error) { g_printerr("Schema refresh fixture: %s\n", error.what()); break; }
                        check.phase = Check::Phase::refreshDropped;
                        g_signal_emit_by_name(self->refreshSchemaButton, "clicked");
                        return G_SOURCE_CONTINUE;
                    case Check::Phase::refreshDropped:
                        if (self->busy) return G_SOURCE_CONTINUE;
                        if (freshTable() != self->relations.end() || self->selection >= 0 || self->inspectedRelation ||
                            !self->displayed.columns.empty()) break;
                        try {
                            Database::writeBatch(self->uri, self->password, {"CREATE EXTENSION file_fdw"});
                        } catch (const std::exception& error) { g_printerr("Extension route fixture: %s\n", error.what()); break; }
                        check.phase = Check::Phase::routes;
                        g_signal_emit_by_name(self->refreshSchemaButton, "clicked");
                        return G_SOURCE_CONTINUE;
                    case Check::Phase::routes: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        if (!gtk_widget_get_visible(self->explorerExtensionMenu) || !gtk_widget_get_visible(self->homeExtensionMenu)) break;
                        auto popover = gtk_menu_button_get_popover(GTK_MENU_BUTTON(self->explorerExtensionMenu));
                        auto list = gtk_popover_get_child(popover);
                        for (auto button = gtk_widget_get_first_child(list); button; button = gtk_widget_get_next_sibling(button)) {
                            if (g_strcmp0(gtk_button_get_label(GTK_BUTTON(button)), "Foreign data · file_fdw") == 0) {
                                check.phase = Check::Phase::extensionView;
                                g_signal_emit_by_name(button, "clicked");
                                return G_SOURCE_CONTINUE;
                            }
                        }
                        break;
                    }
                    case Check::Phase::extensionView: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        GtkWindow* opened = nullptr;
                        auto windows = gtk_window_list_toplevels();
                        for (auto node = windows; node; node = node->next) {
                            auto candidate = GTK_WINDOW(node->data);
                            if (gtk_window_get_transient_for(candidate) != GTK_WINDOW(self->window)) continue;
                            auto panel = static_cast<std::shared_ptr<InsightPanel>*>(g_object_get_data(G_OBJECT(candidate), "extension-insight"));
                            if (panel && (*panel)->name == "file_fdw") { opened = candidate; break; }
                        }
                        g_list_free(windows);
                        if (!opened) break;
                        try {
                            Database::writeBatch(self->uri, self->password, {"DROP EXTENSION file_fdw"});
                        } catch (const std::exception& error) { g_printerr("Extension route fixture: %s\n", error.what()); break; }
                        check.phase = Check::Phase::extensionDropped;
                        const auto panel = *static_cast<std::shared_ptr<InsightPanel>*>(g_object_get_data(G_OBJECT(opened), "extension-insight"));
                        g_signal_emit_by_name(panel->load, "clicked");
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::extensionDropped: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        GtkWindow* inventory = nullptr;
                        bool staleView = false;
                        auto windows = gtk_window_list_toplevels();
                        for (auto node = windows; node; node = node->next) {
                            auto candidate = GTK_WINDOW(node->data);
                            if (gtk_window_get_transient_for(candidate) != GTK_WINDOW(self->window)) continue;
                            staleView |= g_object_get_data(G_OBJECT(candidate), "extension-insight") != nullptr;
                            auto panel = static_cast<ExtensionPanel*>(g_object_get_data(G_OBJECT(candidate), "extension-panel"));
                            if (panel && panel->online && g_str_has_prefix(gtk_label_get_text(GTK_LABEL(panel->notice)),
                                    "file_fdw is no longer installed")) inventory = candidate;
                        }
                        g_list_free(windows);
                        self->startupPassed = std::ranges::find(self->installedDestinations, "file_fdw", &ExtensionInsight::Destination::name) ==
                            self->installedDestinations.end() && inventory && !staleView;
                        if (inventory) gtk_window_destroy(inventory);
                        if (self->startupPassed && g_strcmp0(g_getenv("DBCOWBOY_TEST_VECTOR"), "1") == 0) {
                            self->startupPassed = false;
                            try {
                                auto columns = Database(self->uri, self->password).vectorInventory();
                                auto column = std::ranges::find_if(columns, [](const auto& item) {
                                    return item.table == "dbcowboy_vector_lab" && item.column == "embedding";
                                });
                                if (column == columns.end()) break;
                                check.vectorLab = GTK_WINDOW(self->showVectorLab({*column}));
                                auto panel = static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                                check.phase = Check::Phase::vectorHealth;
                                g_signal_emit_by_name((*panel)->health, "clicked");
                                return G_SOURCE_CONTINUE;
                            } catch (const std::exception& error) { g_printerr("Vector health fixture: %s\n", error.what()); }
                        }
                        break;
                    }
                    case Check::Phase::vectorHealth: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        auto windows = gtk_window_list_toplevels();
                        for (auto node = windows; node; node = node->next) {
                            auto candidate = GTK_WINDOW(node->data);
                            if (gtk_window_get_transient_for(candidate) != check.vectorLab ||
                                g_strcmp0(gtk_window_get_title(candidate), "Column health") != 0) continue;
                            auto root = gtk_window_get_child(candidate);
                            for (auto child = gtk_widget_get_first_child(root); child; child = gtk_widget_get_next_sibling(child))
                                if (GTK_IS_LABEL(child) && g_str_has_prefix(gtk_label_get_text(GTK_LABEL(child)), "All spaces · 5 vectors sampled"))
                                    self->startupPassed = true;
                            gtk_window_destroy(candidate);
                            break;
                        }
                        g_list_free(windows);
                        if (self->startupPassed) {
                            auto panel = static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                            check.phase = Check::Phase::vectorLabels;
                            g_signal_emit_by_name((*panel)->load, "clicked");
                            return G_SOURCE_CONTINUE;
                        }
                        break;
                    }
                    case Check::Phase::vectorLabels: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        auto option = std::ranges::find_if(panel->inspection.labels, [](const auto& item) { return item.first == "row:id"; });
                        if (!gtk_widget_get_sensitive(panel->labels) || option == panel->inspection.labels.end()) break;
                        check.phase = Check::Phase::vectorRelabeled;
                        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->labels), option - panel->inspection.labels.begin() + 1);
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::vectorRelabeled: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        if (panel->inspection.appliedLabel != "row:id" || panel->inspection.rows.rows.empty() ||
                            panel->inspection.rows.rows.front().front() != "1") break;
                        if (!gtk_widget_get_visible(panel->dimensionPicker) || panel->dimensions.size() != 2 ||
                            panel->dimensions[0].size != 3 || panel->dimensions[1].size != 2) break;
                        const auto minority = panel->dimensions[1].rows.front();
                        auto minorityRow = gtk_list_box_get_row_at_index(GTK_LIST_BOX(panel->sample), minority);
                        if (gtk_widget_get_child_visible(GTK_WIDGET(minorityRow))) break;
                        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->dimensionPicker), 1);
                        if (!gtk_widget_get_child_visible(GTK_WIDGET(minorityRow)) || !panel->anchor() ||
                            (*panel->anchor())[0] != "6" || !panel->focusHistory.empty()) break;
                        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->dimensionPicker), 0);
                        if (gtk_widget_get_child_visible(GTK_WIDGET(minorityRow)) || !panel->anchor() ||
                            (*panel->anchor())[0] != "1") break;
                        const auto color = std::ranges::find(panel->colorKeys, "row:model");
                        if (color == panel->colorKeys.end()) break;
                        check.phase = Check::Phase::vectorColored;
                        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->colorPicker), color - panel->colorKeys.begin() + 1);
                        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->display), 2);
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::vectorColored: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        auto caption = gtk_widget_get_first_child(panel->visualization);
                        auto legend = caption ? gtk_widget_get_next_sibling(caption) : nullptr;
                        auto atlasControls = legend ? gtk_widget_get_next_sibling(legend) : nullptr;
                        auto regionToggle = atlasControls ? gtk_widget_get_first_child(atlasControls) : nullptr;
                        auto clearRegion = regionToggle ? gtk_widget_get_next_sibling(regionToggle) : nullptr;
                        auto atlasZoom = clearRegion ? gtk_widget_get_next_sibling(clearRegion) : nullptr;
                        auto resetZoom = atlasZoom ? gtk_widget_get_next_sibling(atlasZoom) : nullptr;
                        auto atlasScroll = atlasControls ? gtk_widget_get_next_sibling(atlasControls) : nullptr;
                        auto summaryScroll = atlasScroll ? gtk_widget_get_next_sibling(atlasScroll) : nullptr;
                        if (!GTK_IS_TOGGLE_BUTTON(regionToggle) || !GTK_IS_BUTTON(clearRegion) || !GTK_IS_RANGE(atlasZoom) ||
                            !GTK_IS_BUTTON(resetZoom) || !GTK_IS_SCROLLED_WINDOW(atlasScroll) || !GTK_IS_SCROLLED_WINDOW(summaryScroll)) break;
                        auto atlasViewport = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(atlasScroll));
                        auto summaryViewport = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(summaryScroll));
                        if (!GTK_IS_VIEWPORT(atlasViewport) || !GTK_IS_VIEWPORT(summaryViewport)) break;
                        auto atlas = gtk_viewport_get_child(GTK_VIEWPORT(atlasViewport));
                        auto regionSummary = gtk_viewport_get_child(GTK_VIEWPORT(summaryViewport));
                        if (!GTK_IS_DRAWING_AREA(atlas) || !GTK_IS_LABEL(regionSummary)) break;
                        gtk_range_set_value(GTK_RANGE(atlasZoom), 2);
                        const bool zoomed = gtk_drawing_area_get_content_width(GTK_DRAWING_AREA(atlas)) >= 480;
                        g_signal_emit_by_name(resetZoom, "clicked");
                        std::unique_ptr<GListModel, decltype(&g_object_unref)> controllers(gtk_widget_observe_controllers(atlas), g_object_unref);
                        bool regionSelected = false;
                        for (guint index = 0; index < g_list_model_get_n_items(controllers.get()); ++index) {
                            std::unique_ptr<GObject, decltype(&g_object_unref)> controller(
                                G_OBJECT(g_list_model_get_item(controllers.get(), index)), g_object_unref);
                            if (!GTK_IS_GESTURE_DRAG(controller.get())) continue;
                            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(regionToggle), true);
                            g_signal_emit_by_name(controller.get(), "drag-begin", gtk_widget_get_width(atlas) + 1.0, gtk_widget_get_height(atlas) + 1.0);
                            g_signal_emit_by_name(controller.get(), "drag-update", -gtk_widget_get_width(atlas) - 2.0, -gtk_widget_get_height(atlas) - 2.0);
                            g_signal_emit_by_name(controller.get(), "drag-end", -gtk_widget_get_width(atlas) - 2.0, -gtk_widget_get_height(atlas) - 2.0);
                            const auto summary = std::string_view(gtk_label_get_text(GTK_LABEL(regionSummary)));
                            regionSelected = summary.find("embeddings selected") != std::string_view::npos &&
                                !summary.starts_with("0 ") && gtk_widget_get_sensitive(clearRegion);
                            g_signal_emit_by_name(clearRegion, "clicked");
                            regionSelected = regionSelected && !gtk_widget_get_sensitive(clearRegion);
                            break;
                        }
                        auto button = GTK_MENU_BUTTON(panel->metadataButton);
                        if (!gtk_widget_get_sensitive(panel->metadataButton)) break;
                        gtk_menu_button_popup(button);
                        auto popover = gtk_menu_button_get_popover(button);
                        auto metadata = popover ? gtk_popover_get_child(popover) : nullptr;
                        auto heading = metadata ? gtk_widget_get_first_child(metadata) : nullptr;
                        self->startupPassed = zoomed && gtk_range_get_value(GTK_RANGE(atlasZoom)) == 1 && regionSelected &&
                            panel->colorBy == "row:model" && gtk_widget_get_visible(panel->colorPicker) &&
                            GTK_IS_FLOW_BOX(legend) && GTK_IS_LABEL(heading) &&
                            g_strcmp0(gtk_label_get_text(GTK_LABEL(heading)), "1") == 0;
                        gtk_menu_button_popdown(button);
                        g_signal_emit_by_name(panel->pin, "clicked");
                        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->display), 0);
                        gtk_list_box_select_row(GTK_LIST_BOX(panel->sample), gtk_list_box_get_row_at_index(GTK_LIST_BOX(panel->sample), 1));
                        const auto focus = static_cast<VectorPanel::FingerprintStrip*>(g_object_get_data(G_OBJECT(panel->focusFingerprint), "fingerprint"));
                        const auto pinned = static_cast<VectorPanel::FingerprintStrip*>(g_object_get_data(G_OBJECT(panel->referenceFingerprint), "fingerprint"));
                        self->startupPassed = self->startupPassed && gtk_widget_get_visible(panel->fingerprints) &&
                            gtk_widget_get_visible(panel->referenceFingerprintRow) && focus && pinned &&
                            focus->bands.size() == 3 && pinned->bands.size() == 3 && focus->magnitude == 1 && pinned->magnitude == 1 &&
                            focus->bands.front().mean < pinned->bands.front().mean;
                        self->startupPassed = self->startupPassed && gtk_widget_get_sensitive(panel->previousFocus);
                        g_signal_emit_by_name(panel->previousFocus, "clicked");
                        self->startupPassed = self->startupPassed &&
                            gtk_list_box_get_selected_row(GTK_LIST_BOX(panel->sample)) ==
                                gtk_list_box_get_row_at_index(GTK_LIST_BOX(panel->sample), 0) &&
                            !gtk_widget_get_sensitive(panel->previousFocus) && panel->pinnedRow == 0;
                        if (!self->startupPassed) break;
                        self->startupPassed = false;
                        gtk_list_box_select_row(GTK_LIST_BOX(panel->sample), nullptr);
                        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(panel->pastedVector)), " [ 1, 0, 0 ] ", -1);
                        if (panel->anchor() || !gtk_widget_get_sensitive(panel->find)) break;
                        check.phase = Check::Phase::vectorPasted;
                        g_signal_emit_by_name(panel->find, "clicked");
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::vectorPasted: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        const auto saved = self->captureVectorInvestigation(*panel, "Pasted vector fixture");
                        if (!panel->neighborsLoaded || !gtk_widget_get_first_child(panel->neighbors) ||
                            !g_str_has_suffix(gtk_label_get_text(GTK_LABEL(panel->notice)), "anchor pasted vector") ||
                            !saved || saved->restoreNeighbors || !gtk_widget_get_sensitive(panel->exploreNeighbors)) break;
                        check.phase = Check::Phase::vectorRanked;
                        g_signal_emit_by_name(panel->exploreNeighbors, "clicked");
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::vectorRanked: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        const auto anchor = panel->anchor();
                        auto atlas = gtk_widget_get_first_child(panel->visualization);
                        if (!anchor || anchor->size() != 7 || (*anchor)[6] != "0" || panel->colors.metadata.empty() ||
                            gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->display)) != 2 || !GTK_IS_LABEL(atlas) ||
                            !g_str_has_prefix(gtk_label_get_text(GTK_LABEL(atlas)), "PC1") ||
                            g_strcmp0(gtk_label_get_text(GTK_LABEL(panel->sampleHeading)), "Exact neighbors") != 0) break;
                        auto view = self->captureVectorInvestigation(*panel, "Reopen ranked fixture");
                        if (!view || !view->focus || view->rankedSearch) break;
                        view->rankedSearch = VectorRankedSearch{*view->focus, (*anchor)[2], "", 0};
                        check.phase = Check::Phase::vectorRankedRestored;
                        self->openVectorInvestigation(panel, *view);
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::vectorRankedRestored: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        const auto saved = self->captureVectorInvestigation(*panel, "Restored ranked fixture");
                        if (!panel->inspection.ranked || !panel->anchor() || !saved || !saved->rankedSearch ||
                            g_strcmp0(gtk_label_get_text(GTK_LABEL(panel->sampleHeading)), "Exact neighbors") != 0) break;
                        check.phase = Check::Phase::vectorSearchView;
                        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->display), check.searchView);
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::vectorSearchView: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        if (!gtk_widget_get_visible(panel->findInView) || !gtk_widget_get_sensitive(panel->findInView)) break;
                        check.phase = Check::Phase::vectorRankedInView;
                        g_signal_emit_by_name(panel->findInView, "clicked");
                        if (!self->busy) break;
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::vectorRankedInView: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        auto visualization = gtk_widget_get_first_child(panel->visualization);
                        auto first = gtk_list_box_get_row_at_index(GTK_LIST_BOX(panel->sample), 0);
                        auto ranked = first ? gtk_list_box_row_get_child(first) : nullptr;
                        constexpr const char* headings[] = {"Cosine similarity", "PC1", "Pairwise cosine"};
                        if (!panel->inspection.ranked || !panel->rankedSearch || panel->inspection.rows.rows.empty() ||
                            panel->anchor() != &panel->inspection.rows.rows.front() ||
                            gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->display)) != check.searchView || !GTK_IS_LABEL(visualization) ||
                            !g_str_has_prefix(gtk_label_get_text(GTK_LABEL(visualization)), headings[check.searchView - 1]) || !GTK_IS_LABEL(ranked) ||
                            !g_str_has_prefix(gtk_label_get_text(GTK_LABEL(ranked)), "1. ") ||
                            !g_strstr_len(gtk_label_get_text(GTK_LABEL(ranked)), -1, " · Distance 0")) break;
                        if (check.searchView < 3) {
                            check.phase = Check::Phase::vectorSearchView;
                            gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->display), ++check.searchView);
                            return G_SOURCE_CONTINUE;
                        }
                        g_print("Vector Lab exact rankings retained Constellation, PCA atlas, and Similarity matrix.\n");
                        gtk_window_destroy(check.vectorLab);
                        check.vectorLab = nullptr;
                        try {
                            const auto columns = Database(self->uri, self->password).vectorInventory();
                            const auto source = std::ranges::find(columns, "dbcowboy_vector_pipeline", &VectorColumnInfo::table);
                            if (source == columns.end()) break;
                            check.vectorLab = GTK_WINDOW(self->showVectorLab({*source}));
                            const auto pipeline = *static_cast<std::shared_ptr<VectorPanel>*>(
                                g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                            check.phase = Check::Phase::pipelineSample;
                            g_signal_emit_by_name(pipeline->load, "clicked");
                            return G_SOURCE_CONTINUE;
                        } catch (const std::exception& error) { g_printerr("Pipeline recovery fixture: %s\n", error.what()); }
                        break;
                    }
                    case Check::Phase::pipelineSample: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        const auto& rows = panel->inspection.rows.rows;
                        const auto leftOnly = std::ranges::find_if(rows, [](const auto& row) { return row[0] == "Left document"; });
                        if (leftOnly == rows.end()) break;
                        gtk_list_box_select_row(GTK_LIST_BOX(panel->sample),
                            gtk_list_box_get_row_at_index(GTK_LIST_BOX(panel->sample), leftOnly - rows.begin()));
                        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->display), 4);
                        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->targetSpace), 1);
                        if (!gtk_widget_get_sensitive(panel->loadMatches)) break;
                        check.phase = Check::Phase::pipelineMissing;
                        g_signal_emit_by_name(panel->loadMatches, "clicked");
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::pipelineMissing: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        const auto explore = gtk_widget_get_last_child(panel->pipelineOutput);
                        if (!GTK_IS_BUTTON(explore) || g_strcmp0(gtk_button_get_label(GTK_BUTTON(explore)), "Explore other space") != 0 ||
                            !panel->candidates.rows.empty() || panel->otherSpaces.size() != 1) break;
                        check.table = panel->otherSpaces.front();
                        check.phase = Check::Phase::pipelineExplore;
                        g_signal_emit_by_name(explore, "clicked");
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::pipelineExplore: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        self->startupPassed = panel->inspection.appliedScope == check.table && !panel->inspection.rows.rows.empty() &&
                            std::ranges::all_of(panel->inspection.rows.rows, [&](const auto& row) { return row[2] == check.table; });
                        gtk_window_destroy(check.vectorLab);
                        break;
                    }
                }
            }
            if (!self->startupPassed) g_printerr("Workbench flow stopped at phase %d: %s\n", static_cast<int>(check.phase),
                gtk_label_get_text(GTK_LABEL(self->status)));
            if (check.cancelRefreshSignal) g_signal_handler_disconnect(self->cancelSQLButton, check.cancelRefreshSignal);
            self->workspaceWritable = false;
            g_application_quit(G_APPLICATION(self->app));
            return G_SOURCE_REMOVE;
        }, check, +[](gpointer data) {
            std::unique_ptr<Check> check(static_cast<Check*>(data));
            g_object_unref(check->modal);
            std::error_code ignored;
            std::filesystem::remove_all(check->path, ignored);
        });
    }

    void restoreWindowPlacement() {
        WindowPlacement placement;
        try { placement = store.windowPlacement(); }
        catch (const std::exception& error) { g_message("Could not read the saved window placement: %s", error.what()); }
        gtk_window_set_default_size(GTK_WINDOW(window), placement.width, placement.height);
        if (placement.maximized) gtk_window_maximize(GTK_WINDOW(window));
    }

    void saveWindowPlacement(GtkWindow* mainWindow) {
        WindowPlacement placement;
        gtk_window_get_default_size(mainWindow, &placement.width, &placement.height);
        placement.maximized = gtk_window_is_maximized(mainWindow);
        try { store.saveWindowPlacement(placement); }
        catch (const std::exception& error) { g_message("Could not save the window placement: %s", error.what()); }
    }

    void showWindow() {
        if (window && !closing) {
            gtk_window_present(GTK_WINDOW(window));
            return;
        }
        if (busy) return;
        closing = false;
        uri.clear();
        ++homeRequest;
        installedDestinations.clear();
        password.clear();
        activeProfile.clear();
        history.clear();
        relations.clear();
        selection = -1;
        queryTabs.clear();
        displayed = {};
        nextTab = 1;
        window = gtk_application_window_new(app);
        g_signal_connect(window, "close-request", G_CALLBACK(+[](GtkWindow* mainWindow, gpointer data) -> gboolean {
            auto self = static_cast<Workspace*>(data);
            if (!self->pending.empty()) {
                if (!self->busy) self->review();
                return true;
            }
            self->flushDrafts();
            self->saveWindowPlacement(mainWindow);
            self->closing = true;
            return false;
        }), this);
        gtk_window_set_title(GTK_WINDOW(window), "DB Cowboy");
        restoreWindowPlacement();

        auto header = gtk_header_bar_new();
        gtk_widget_add_css_class(header, "survey-header");
        gtk_window_set_titlebar(GTK_WINDOW(window), header);
        // Survey Office title bar: Rowdy and the name on the left, command search in the middle, scope on the right.
        auto identity = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        gtk_box_append(GTK_BOX(identity), rowdyArt("rowdy-review", 32));
        auto brandName = label("DB Cowboy");
        gtk_widget_add_css_class(brandName, "survey-brand");
        gtk_box_append(GTK_BOX(identity), brandName);
        gtk_header_bar_pack_start(GTK_HEADER_BAR(header), identity);
        commandsButton = gtk_button_new();
        auto searchContent = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 24);
        auto searchHint = label("Search commands and objects");
        gtk_widget_set_hexpand(searchHint, true);
        gtk_label_set_xalign(GTK_LABEL(searchHint), 0);
        auto searchKeys = label("Ctrl K");
        gtk_widget_add_css_class(searchKeys, "survey-search-keys");
        gtk_box_append(GTK_BOX(searchContent), searchHint);
        gtk_box_append(GTK_BOX(searchContent), searchKeys);
        gtk_button_set_child(GTK_BUTTON(commandsButton), searchContent);
        gtk_widget_add_css_class(commandsButton, "survey-search");
        gtk_widget_set_size_request(commandsButton, 345, -1);
        gtk_widget_set_tooltip_text(commandsButton, "Search commands (Ctrl+K)");
        gtk_accessible_update_property(GTK_ACCESSIBLE(commandsButton), GTK_ACCESSIBLE_PROPERTY_LABEL, "Commands", -1);
        gtk_header_bar_set_title_widget(GTK_HEADER_BAR(header), commandsButton);
        homeToggle = gtk_button_new_with_label("Workbench");
        gtk_widget_add_css_class(homeToggle, "survey-action");
        gtk_header_bar_pack_start(GTK_HEADER_BAR(header), homeToggle);
        g_signal_connect_swapped(homeToggle, "clicked", G_CALLBACK(+[](Workspace* self) {
            self->switchHome(gtk_stack_get_visible_child(GTK_STACK(self->mainPages)) != self->homePage);
        }), this);
        const char* appearanceOptions[] = {"System", "Survey Paper", "Blueprint", "Canyon Clay", "Pine Night", "Midnight Transit", nullptr};
        appearancePicker = gtk_drop_down_new_from_strings(appearanceOptions);
        gtk_accessible_update_property(GTK_ACCESSIBLE(appearancePicker), GTK_ACCESSIBLE_PROPERTY_LABEL, "Appearance", -1);
        gtk_widget_set_tooltip_text(appearancePicker, "Appearance");
        gtk_header_bar_pack_start(GTK_HEADER_BAR(header), appearancePicker);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(appearancePicker), static_cast<guint>(appearance));
        g_signal_connect(appearancePicker, "notify::selected", G_CALLBACK(+[](GObject* source, GParamSpec*, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            auto position = gtk_drop_down_get_selected(GTK_DROP_DOWN(source));
            if (position >= appearanceKeys.size()) return;
            auto choice = static_cast<WorkspaceAppearance>(position);
            if (choice == self->appearance) return;
            self->applyAppearance(choice);
            if (self->startupCheck) return;
            try {
                self->store.saveAppearance(choice);
            } catch (const std::exception& error) {
                auto message = std::string("Appearance changed for this session. Could not save it. ") + error.what();
                gtk_label_set_text(GTK_LABEL(self->status), message.c_str());
            }
        }), this);
        g_signal_connect_swapped(commandsButton, "clicked", G_CALLBACK(+[](Workspace* self) {
            self->openCommands();
        }), this);
        auto commandShortcut = gtk_event_controller_key_new();
        gtk_event_controller_set_propagation_phase(commandShortcut, GTK_PHASE_CAPTURE);
        g_signal_connect(commandShortcut, "key-pressed", G_CALLBACK(+[](GtkEventControllerKey*, guint key, guint,
                         GdkModifierType modifiers, gpointer data) -> gboolean {
            auto self = static_cast<Workspace*>(data);
            if (key == GDK_KEY_Escape && self->sqlCancellation) {
                self->cancelSQL();
                return true;
            }
            if (self->handleTableShortcut(key, modifiers)) return true;
            if (key == GDK_KEY_1 && (modifiers & GDK_CONTROL_MASK) &&
                !(modifiers & (GDK_SHIFT_MASK | GDK_ALT_MASK | GDK_SUPER_MASK))) {
                self->switchHome(gtk_stack_get_visible_child(GTK_STACK(self->mainPages)) != self->homePage);
                return true;
            }
            if (!(modifiers & GDK_CONTROL_MASK) || (modifiers & (GDK_SHIFT_MASK | GDK_ALT_MASK | GDK_SUPER_MASK)) ||
                gdk_keyval_to_lower(key) != GDK_KEY_k) return false;
            if (self->busy) return false;
            self->openCommands();
            return true;
        }), this);
        gtk_widget_add_controller(window, commandShortcut);
        writeLabel = label("Read-only");
        gtk_header_bar_pack_end(GTK_HEADER_BAR(header), writeLabel);
        productionBadge = label("Production");
        gtk_widget_add_css_class(productionBadge, "warning");
        gtk_header_bar_pack_end(GTK_HEADER_BAR(header), productionBadge);
        endpoint = label("");
        gtk_label_set_max_width_chars(GTK_LABEL(endpoint), 50);
        gtk_label_set_ellipsize(GTK_LABEL(endpoint), PANGO_ELLIPSIZE_MIDDLE);
        gtk_header_bar_pack_end(GTK_HEADER_BAR(header), endpoint);

        auto root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_widget_add_css_class(root, "survey");
        gtk_window_set_child(GTK_WINDOW(window), root);
        auto connection = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        pad(connection, 12);
        gtk_box_append(GTK_BOX(root), connection);
        const char* filters[] = {"New connection", nullptr};
        profilePicker = gtk_drop_down_new_from_strings(filters);
        gtk_box_append(GTK_BOX(connection), profilePicker);
        entry = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "PostgreSQL connection URL");
        gtk_entry_set_visibility(GTK_ENTRY(entry), false);
        gtk_widget_set_hexpand(entry, true);
        gtk_box_append(GTK_BOX(connection), entry);
        passwordEntry = gtk_entry_new();
        gtk_entry_set_visibility(GTK_ENTRY(passwordEntry), false);
        gtk_entry_set_placeholder_text(GTK_ENTRY(passwordEntry), "Password (optional)");
        gtk_editable_set_width_chars(GTK_EDITABLE(passwordEntry), 14);
        gtk_box_append(GTK_BOX(connection), passwordEntry);
        g_signal_connect_swapped(entry, "changed", G_CALLBACK(+[](GtkEditable* password) {
            gtk_editable_set_text(password, "");
        }), passwordEntry);
        connect = gtk_button_new_with_label("Connect");
        gtk_widget_add_css_class(connect, "suggested-action");
        gtk_box_append(GTK_BOX(connection), connect);
        disconnectButton = gtk_button_new_with_label("Disconnect");
        gtk_box_append(GTK_BOX(connection), disconnectButton);
        sshButton = gtk_button_new_with_label("SSH…");
        gtk_box_append(GTK_BOX(connection), sshButton);
        g_signal_connect_swapped(sshButton, "clicked", G_CALLBACK(+[](Workspace* w) { w->configureSsh(); }), this);
        profileSave = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(profileSave), "Profile actions");
        auto savePopover = gtk_popover_new();
        auto saveForm = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(saveForm, 12);
        auto testProfile = gtk_button_new_with_label("Test connection");
        connectionLibraryButton = gtk_button_new_with_label("Connection library…");
        auto newProfile = gtk_button_new_with_label("New connection…");
        profileRemove = gtk_button_new_with_label("Remove saved profile…");
        gtk_box_append(GTK_BOX(saveForm), connectionLibraryButton);
        gtk_box_append(GTK_BOX(saveForm), newProfile);
        gtk_box_append(GTK_BOX(saveForm), testProfile);
        gtk_box_append(GTK_BOX(saveForm), profileRemove);
        profileEditor = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_box_append(GTK_BOX(profileEditor), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
        gtk_box_append(GTK_BOX(profileEditor), label("Current connection"));
        gtk_box_append(GTK_BOX(saveForm), profileEditor);
        profileName = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(profileName), "Connection name");
        auto confirmSave = gtk_button_new_with_label("Save");
        gtk_box_append(GTK_BOX(profileEditor), profileName);
        profileProduction = gtk_check_button_new_with_label("Production connection");
        gtk_box_append(GTK_BOX(profileEditor), profileProduction);
        profilePasswordPolicy = gtk_drop_down_new_from_strings(profilePasswordPolicies);
        gtk_accessible_update_property(GTK_ACCESSIBLE(profilePasswordPolicy), GTK_ACCESSIBLE_PROPERTY_LABEL, "Password storage", -1);
        gtk_box_append(GTK_BOX(profileEditor), label("Password storage"));
        gtk_box_append(GTK_BOX(profileEditor), profilePasswordPolicy);
        profileNotice = label("");
        gtk_label_set_wrap(GTK_LABEL(profileNotice), true);
        gtk_box_append(GTK_BOX(profileEditor), confirmSave);
        gtk_box_append(GTK_BOX(saveForm), profileNotice);
        gtk_popover_set_child(GTK_POPOVER(savePopover), saveForm);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(profileSave), savePopover);
        g_signal_connect(savePopover, "notify::visible", G_CALLBACK(+[](GObject* popover, GParamSpec*, gpointer data) {
            if (!gtk_widget_get_visible(GTK_WIDGET(popover))) return;
            auto self = static_cast<Workspace*>(data);
            auto profile = self->connectedProfile();
            gtk_widget_set_visible(self->profileEditor, !self->uri.empty() && self->profileStoreReady);
            gtk_widget_set_sensitive(self->profileRemove, self->profileStoreReady && self->selectedConnection());
            gtk_label_set_text(GTK_LABEL(self->profileNotice), "");
            gtk_editable_set_text(GTK_EDITABLE(self->profileName), profile ? profile->name.c_str() : "");
            gtk_check_button_set_active(GTK_CHECK_BUTTON(self->profileProduction), profile && profile->production);
            gtk_drop_down_set_selected(GTK_DROP_DOWN(self->profilePasswordPolicy),
                static_cast<guint>(profile ? profile->passwordPolicy() : ProfilePasswordPolicy::ask));
        }), this);
        g_signal_connect_swapped(testProfile, "clicked", G_CALLBACK(+[](Workspace* w) { w->testConnection(); }), this);
        g_signal_connect_swapped(connectionLibraryButton, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->profileSave));
            w->showConnections();
        }), this);
        g_signal_connect_swapped(newProfile, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->profileSave));
            w->showConnectionEditor();
        }), this);
        g_signal_connect_swapped(profileRemove, "clicked", G_CALLBACK(+[](Workspace* w) { w->confirmRemoveProfile(); }), this);
        gtk_box_append(GTK_BOX(connection), profileSave);
        extensions = gtk_button_new_with_label("Extensions");
        activity = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(activity), "Activity");
        auto activityPopover = gtk_popover_new();
        auto activityChoices = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        pad(activityChoices, 6);
        actionButton(activityChoices, "Server sessions and query history", [this] {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(activity));
            showActivity(false);
        });
        largestTablesButton = actionButton(activityChoices, "Largest tables", [this] {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(activity));
            showCatalogue("Largest tables", Database::largestTables);
        });
        idleIndexesButton = actionButton(activityChoices, "Indexes with zero scans", [this] {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(activity));
            showCatalogue("Indexes with zero scans", Database::idleIndexes);
        });
        gtk_popover_set_child(GTK_POPOVER(activityPopover), activityChoices);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(activity), activityPopover);
        vectors = gtk_button_new_with_label("Vector Lab");
        gtk_box_append(GTK_BOX(connection), extensions);
        gtk_box_append(GTK_BOX(connection), activity);
        gtk_box_append(GTK_BOX(connection), vectors);

        auto split = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
        mainPages = gtk_stack_new();
        gtk_widget_set_vexpand(mainPages, true);
        gtk_box_append(GTK_BOX(root), mainPages);
        buildHome();
        gtk_stack_add_named(GTK_STACK(mainPages), split, "workbench");
        switchHome(!startupCheck);
        auto sidebar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        objectExplorer = sidebar;
        pad(sidebar, 12);
        gtk_widget_set_size_request(sidebar, 230, -1);
        auto explorerHeader = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        findObjectArt = rowdyArt("04-find-object", 40);
        offlineArt = rowdyArt("10-offline", 40);
        gtk_widget_set_visible(findObjectArt, !uri.empty());
        gtk_widget_set_visible(offlineArt, uri.empty());
        gtk_box_append(GTK_BOX(explorerHeader), findObjectArt);
        gtk_box_append(GTK_BOX(explorerHeader), offlineArt);
        auto explorerTitle = label("Object explorer");
        gtk_widget_set_hexpand(explorerTitle, true);
        gtk_box_append(GTK_BOX(explorerHeader), explorerTitle);
        refreshSchemaButton = gtk_button_new_from_icon_name("view-refresh-symbolic");
        gtk_widget_add_css_class(refreshSchemaButton, "flat");
        gtk_widget_set_tooltip_text(refreshSchemaButton, "Refresh schema");
        gtk_accessible_update_property(GTK_ACCESSIBLE(refreshSchemaButton), GTK_ACCESSIBLE_PROPERTY_LABEL, "Refresh schema", -1);
        g_signal_connect_swapped(refreshSchemaButton, "clicked", G_CALLBACK(+[](Workspace* self) { self->refreshSchema(); }), this);
        gtk_box_append(GTK_BOX(explorerHeader), refreshSchemaButton);
        gtk_box_append(GTK_BOX(sidebar), explorerHeader);
        explorerSearch = gtk_search_entry_new();
        gtk_box_append(GTK_BOX(sidebar), explorerSearch);
        explorerExtensionMenu = extensionMenu(sidebar);
        objects = gtk_list_box_new();
        gtk_list_box_set_filter_func(GTK_LIST_BOX(objects), +[](GtkListBoxRow* row, gpointer data) -> gboolean {
            const auto* value = static_cast<const char*>(g_object_get_data(G_OBJECT(row), "qualified-name"));
            if (!value) return false;
            auto text = g_utf8_casefold(value, -1);
            auto filter = g_utf8_casefold(gtk_editable_get_text(GTK_EDITABLE(data)), -1);
            bool match = std::string(text).find(filter) != std::string::npos;
            g_free(text);
            g_free(filter);
            return match;
        }, explorerSearch, nullptr);
        gtk_list_box_set_header_func(GTK_LIST_BOX(objects), +[](GtkListBoxRow* row, GtkListBoxRow* previous, gpointer) {
            const auto schema = static_cast<const char*>(g_object_get_data(G_OBJECT(row), "schema"));
            const auto before = previous ? static_cast<const char*>(g_object_get_data(G_OBJECT(previous), "schema")) : nullptr;
            if (!schema || g_strcmp0(schema, before) == 0) {
                gtk_list_box_row_set_header(row, nullptr);
                return;
            }
            auto heading = label(schema);
            gtk_widget_add_css_class(heading, "heading");
            pad(heading, 7);
            gtk_list_box_row_set_header(row, heading);
        }, nullptr, nullptr);
        g_signal_connect_swapped(explorerSearch, "search-changed", G_CALLBACK(gtk_list_box_invalidate_filter), objects);
        gtk_box_append(GTK_BOX(sidebar), scroller(objects));
        gtk_paned_set_start_child(GTK_PANED(split), sidebar);
        gtk_paned_set_resize_start_child(GTK_PANED(split), false);

        auto detail = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(detail, 14);
        gtk_paned_set_end_child(GTK_PANED(split), detail);
        title = label("Connect to PostgreSQL");
        gtk_widget_add_css_class(title, "workspace-title");
        gtk_widget_set_hexpand(title, true);
        auto detailHeader = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_box_append(GTK_BOX(detailHeader), title);
        explorerToggle = gtk_button_new_from_icon_name("sidebar-show-symbolic");
        gtk_widget_set_tooltip_text(explorerToggle, "Hide object explorer");
        gtk_accessible_update_property(GTK_ACCESSIBLE(explorerToggle), GTK_ACCESSIBLE_PROPERTY_LABEL, "Hide object explorer", -1);
        g_signal_connect_swapped(explorerToggle, "clicked", G_CALLBACK(+[](Workspace* self) { self->toggleObjectExplorer(); }), this);
        gtk_box_append(GTK_BOX(detailHeader), explorerToggle);
        gtk_box_append(GTK_BOX(detail), detailHeader);
        auto tabs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        for (size_t i = 0; i < relationTabs.size(); ++i) {
            auto tab = gtk_button_new_with_label(relationTitles[i]);
            auto tip = std::string(relationTitles[i]) + " · Alt+" + std::to_string(i + 1);
            if (i == static_cast<size_t>(RelationSection::relationships)) tip = "Inspect relationships. Alt+5 opens the diagram.";
            gtk_widget_set_tooltip_text(tab, tip.c_str());
            relationTabs[i] = tab;
            g_object_set_data(G_OBJECT(tab), "section", GUINT_TO_POINTER(i));
            g_signal_connect(tab, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                auto self = static_cast<Workspace*>(data);
                self->inspect(static_cast<RelationSection>(GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button), "section"))));
            }), this);
            gtk_box_append(GTK_BOX(tabs), tab);
        }
        refreshTableButton = gtk_button_new_from_icon_name("view-refresh-symbolic");
        gtk_widget_set_tooltip_text(refreshTableButton, "Refresh table view");
        gtk_accessible_update_property(GTK_ACCESSIBLE(refreshTableButton), GTK_ACCESSIBLE_PROPERTY_LABEL, "Refresh table view", -1);
        g_signal_connect_swapped(refreshTableButton, "clicked", G_CALLBACK(+[](Workspace* self) { self->refreshTableView(); }), this);
        gtk_box_append(GTK_BOX(tabs), refreshTableButton);
        exportButton = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(exportButton), "Export");
        auto exportPopover = gtk_popover_new();
        auto exportOptions = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        pad(exportOptions, 6);
        actionButton(exportOptions, "CSV…", [this] { gtk_menu_button_popdown(GTK_MENU_BUTTON(exportButton)); exportRows(false); });
        actionButton(exportOptions, "JSON…", [this] { gtk_menu_button_popdown(GTK_MENU_BUTTON(exportButton)); exportRows(true); });
        gtk_popover_set_child(GTK_POPOVER(exportPopover), exportOptions);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(exportButton), exportPopover);
        gtk_box_append(GTK_BOX(tabs), exportButton);
        chartButton = gtk_button_new_with_label("Chart");
        gtk_box_append(GTK_BOX(tabs), chartButton);
        relationshipButton = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(relationshipButton), "Table");
        auto tablePopover = gtk_popover_new();
        auto tableOptions = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        pad(tableOptions, 8);
        gtk_popover_set_child(GTK_POPOVER(tablePopover), tableOptions);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(relationshipButton), tablePopover);
        auto tableDraft = gtk_button_new_with_label("Query this table in SQL");
        auto diagram = gtk_button_new_with_label("Relationship diagram");
        g_signal_connect(tableDraft, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            gtk_menu_button_popdown(GTK_MENU_BUTTON(self->relationshipButton));
            self->openTableDraft();
        }), this);
        g_signal_connect(diagram, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            gtk_menu_button_popdown(GTK_MENU_BUTTON(self->relationshipButton));
            self->openRelationships();
        }), this);
        gtk_box_append(GTK_BOX(tableOptions), tableDraft);
        gtk_box_append(GTK_BOX(tableOptions), diagram);
        gtk_box_append(GTK_BOX(tabs), relationshipButton);
        resultPicker = gtk_drop_down_new(nullptr, nullptr);
        gtk_widget_set_visible(resultPicker, false);
        gtk_accessible_update_property(GTK_ACCESSIBLE(resultPicker), GTK_ACCESSIBLE_PROPERTY_LABEL, "Query output", -1);
        gtk_box_append(GTK_BOX(tabs), resultPicker);
        closePlan = gtk_button_new_from_icon_name("window-close-symbolic");
        gtk_widget_set_tooltip_text(closePlan, "Close query plan");
        gtk_accessible_update_property(GTK_ACCESSIBLE(closePlan), GTK_ACCESSIBLE_PROPERTY_LABEL, "Close query plan", -1);
        gtk_widget_set_visible(closePlan, false);
        gtk_box_append(GTK_BOX(tabs), closePlan);
        gtk_box_append(GTK_BOX(detail), tabs);
        auto rowActions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        previousPage = gtk_button_new_from_icon_name("go-previous-symbolic");
        nextPage = gtk_button_new_from_icon_name("go-next-symbolic");
        pageSummary = label("");
        gtk_widget_set_tooltip_text(previousPage, "Previous page");
        gtk_widget_set_tooltip_text(nextPage, "Next page");
        gtk_accessible_update_property(GTK_ACCESSIBLE(previousPage), GTK_ACCESSIBLE_PROPERTY_LABEL, "Previous page", -1);
        gtk_accessible_update_property(GTK_ACCESSIBLE(nextPage), GTK_ACCESSIBLE_PROPERTY_LABEL, "Next page", -1);
        g_signal_connect(previousPage, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            if (self->pending.empty() && self->tablePage > 0)
                self->inspect(RelationSection::rows, self->tablePage - 1);
        }), this);
        g_signal_connect(nextPage, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            if (self->pending.empty() && self->displayed.truncated)
                self->inspect(RelationSection::rows, self->tablePage + 1);
        }), this);
        for (auto item : {previousPage, nextPage, pageSummary}) gtk_box_append(GTK_BOX(rowActions), item);
        writeToggle = gtk_check_button_new_with_label("Enable row edits");
        stageInsert = gtk_button_new_with_label("Stage insert");
        stageUpdate = gtk_button_new_with_label("Stage update");
        stageDelete = gtk_button_new_with_label("Stage delete");
        for (auto action : {writeToggle, stageInsert, stageUpdate, stageDelete})
            gtk_box_append(GTK_BOX(rowActions), action);
        gtk_box_append(GTK_BOX(detail), rowActions);
        stagedChangesBar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        stagedChangesLabel = label("");
        gtk_widget_set_hexpand(stagedChangesLabel, true);
        gtk_box_append(GTK_BOX(stagedChangesBar), stagedChangesLabel);
        discardChangesButton = actionButton(stagedChangesBar, "Discard batch…", [this] { confirmDiscardBatch(); });
        reviewButton = gtk_button_new_with_label("Review & apply");
        gtk_box_append(GTK_BOX(stagedChangesBar), reviewButton);
        gtk_box_append(GTK_BOX(detail), stagedChangesBar);
        resultTools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gridSearch = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(gridSearch), "Search loaded rows");
        gtk_accessible_update_property(GTK_ACCESSIBLE(gridSearch), GTK_ACCESSIBLE_PROPERTY_LABEL, "Search loaded rows", -1);
        gtk_widget_set_hexpand(gridSearch, true);
        g_signal_connect(gridSearch, "changed", G_CALLBACK(+[](GtkEditable* entry, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            const char* text = gtk_editable_get_text(entry);
            if (self->gridOptions.search == text) return;
            self->gridOptions.search = text;
            self->renderResult();
        }), this);
        resetGridButton = gtk_button_new_with_label("Reset view");
        g_signal_connect(resetGridButton, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            self->gridOptions = {};
            gtk_editable_set_text(GTK_EDITABLE(self->gridSearch), "");
            self->renderResult();
        }), this);
        gridSummary = label("");
        gtk_widget_add_css_class(gridSummary, "dim-label");
        for (auto control : {gridSearch, resetGridButton, gridSummary}) gtk_box_append(GTK_BOX(resultTools), control);
        copyGridSelection = actionButton(resultTools, "Copy selection", [this] { copyResultSelection(); });
        gtk_box_append(GTK_BOX(detail), resultTools);
        output = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        rowPreview = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
        gtk_widget_set_vexpand(rowPreview, true);
        gtk_paned_set_start_child(GTK_PANED(rowPreview), output);
        inspector = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(inspector, 12);
        auto inspectorScroll = scroller(inspector);
        gtk_widget_set_size_request(inspectorScroll, 205, -1);
        gtk_paned_set_end_child(GTK_PANED(rowPreview), inspectorScroll);
        gtk_paned_set_resize_end_child(GTK_PANED(rowPreview), false);
        gtk_box_append(GTK_BOX(detail), rowPreview);
        planHost = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_widget_set_vexpand(planHost, true);
        gtk_widget_set_visible(planHost, false);
        gtk_box_append(GTK_BOX(detail), planHost);
        showInspector(selectedRow);
        auto queryArea = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
        auto actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        readOnlySQL = gtk_check_button_new_with_label("Read-only SQL");
        gtk_check_button_set_active(GTK_CHECK_BUTTON(readOnlySQL), true);
        gtk_widget_set_tooltip_text(readOnlySQL, "Turn off to review and confirm each run that can write to PostgreSQL.");
        gtk_box_append(GTK_BOX(actions), readOnlySQL);
        run = gtk_button_new_with_label("Run statement");
        runAll = gtk_button_new_with_label("Run all");
        explain = gtk_button_new_with_label("Explain plan");
        formatButton = gtk_button_new_with_label("Format SQL");
        completionButton = gtk_button_new_with_label("Completions");
        auto newTab = gtk_button_new_with_label("New tab");
        removeTab = gtk_button_new_with_label("Close tab");
        historyButton = gtk_button_new_with_label("Query history");
        g_signal_connect_swapped(historyButton, "clicked", G_CALLBACK(+[](Workspace* self) {
            self->showActivity(true);
        }), this);
        queryTools = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(queryTools), "Query tools");
        auto queryPopover = gtk_popover_new();
        auto queryChoices = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        pad(queryChoices, 6);
        auto details = gtk_button_new_with_label("Query details…");
        auto openFile = gtk_button_new_with_label("Open SQL file…");
        auto saveFile = gtk_button_new_with_label("Save SQL file…");
        copyQueryRow = gtk_button_new_with_label("Copy selected row as JSON");
        auto saveSnippet = gtk_button_new_with_label("Save as snippet…");
        auto queryLibrary = gtk_button_new_with_label("Query library…");
        savedChartsButton = gtk_button_new_with_label("Saved charts…");
        reopenButton = gtk_button_new_with_label("Reopen closed query");
        moveTabLeft = gtk_button_new_with_label("Move tab left");
        moveTabRight = gtk_button_new_with_label("Move tab right");
        for (auto choice : {details, openFile, saveFile, copyQueryRow, saveSnippet, queryLibrary, savedChartsButton, reopenButton, moveTabLeft, moveTabRight})
            gtk_box_append(GTK_BOX(queryChoices), choice);
        gtk_popover_set_child(GTK_POPOVER(queryPopover), queryChoices);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(queryTools), queryPopover);
        for (auto action : {run, runAll, explain, formatButton, completionButton, newTab, removeTab, historyButton, queryTools})
            gtk_box_append(GTK_BOX(actions), action);
        notebook = gtk_notebook_new();
        gtk_notebook_set_scrollable(GTK_NOTEBOOK(notebook), true);
        gtk_box_append(GTK_BOX(queryArea), notebook);
        queryCaret = label("Ln 1, Col 1 · PostgreSQL · UTF-8");
        gtk_widget_add_css_class(queryCaret, "dim-label");
        gtk_box_append(GTK_BOX(queryArea), queryCaret);
        gtk_box_append(GTK_BOX(queryArea), actions);
        gtk_box_append(GTK_BOX(detail), queryArea);
        status = label("Disconnected");
        gtk_label_set_wrap(GTK_LABEL(status), true);
        gtk_label_set_selectable(GTK_LABEL(status), true);
        pad(status, 10);
        auto footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        auto sessionLogToggle = buildSessionLog();
        gtk_widget_set_margin_start(sessionLogToggle, 10);
        gtk_box_append(GTK_BOX(footer), sessionLogToggle);
        g_signal_connect_swapped(status, "notify::label", G_CALLBACK(+[](Workspace* self) { self->recordSessionEvent(); }), this);
        gtk_widget_set_hexpand(status, true);
        gtk_box_append(GTK_BOX(footer), status);
        elapsedOperation = label("");
        gtk_widget_add_css_class(elapsedOperation, "dim-label");
        gtk_widget_set_margin_end(elapsedOperation, 10);
        gtk_box_append(GTK_BOX(footer), elapsedOperation);
        cancelSQLButton = gtk_button_new_with_label("Cancel SQL");
        gtk_widget_set_valign(cancelSQLButton, GTK_ALIGN_CENTER);
        gtk_widget_set_margin_end(cancelSQLButton, 10);
        gtk_box_append(GTK_BOX(footer), cancelSQLButton);
        gtk_box_append(GTK_BOX(root), footer);
        g_signal_connect_swapped(cancelSQLButton, "clicked", G_CALLBACK(+[](Workspace* w) { w->cancelSQL(); }), this);

        g_signal_connect_swapped(connect, "clicked", G_CALLBACK(+[](Workspace* w) { w->open(); }), this);
        g_signal_connect_swapped(disconnectButton, "clicked", G_CALLBACK(+[](Workspace* w) { w->disconnect(); }), this);
        g_signal_connect_swapped(entry, "activate", G_CALLBACK(+[](Workspace* w) { w->open(); }), this);
        g_signal_connect_swapped(passwordEntry, "activate", G_CALLBACK(+[](Workspace* w) { w->open(); }), this);
        g_signal_connect(profilePicker, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            static_cast<Workspace*>(data)->pickProfile();
        }), this);
        g_signal_connect_swapped(confirmSave, "clicked", G_CALLBACK(+[](Workspace* w) { w->saveProfile(); }), this);
        g_signal_connect_swapped(profileName, "activate", G_CALLBACK(+[](Workspace* w) { w->saveProfile(); }), this);
        g_signal_connect_swapped(run, "clicked", G_CALLBACK(+[](Workspace* w) { w->query(false); }), this);
        g_signal_connect_swapped(runAll, "clicked", G_CALLBACK(+[](Workspace* w) { w->query(false, true); }), this);
        g_signal_connect_swapped(explain, "clicked", G_CALLBACK(+[](Workspace* w) { w->query(true); }), this);
        g_signal_connect_swapped(formatButton, "clicked", G_CALLBACK(+[](Workspace* w) { w->formatSQL(); }), this);
        g_signal_connect_swapped(completionButton, "clicked", G_CALLBACK(+[](Workspace* w) { w->completeSQL(); }), this);
        g_signal_connect(resultPicker, "notify::selected", G_CALLBACK(+[](GObject* picker, GParamSpec*, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            if (self->updatingResults) return;
            auto page = gtk_notebook_get_current_page(GTK_NOTEBOOK(self->notebook));
            auto selection = gtk_drop_down_get_selected(GTK_DROP_DOWN(picker));
            if (page < 0 || static_cast<size_t>(page) >= self->queryTabs.size()) return;
            auto& tab = self->queryTabs[page];
            const auto resultCount = std::max<size_t>(1, tab.batch.size());
            if (selection < resultCount) {
                if (!tab.selectedPlan && tab.selectedResult == selection) return;
                tab.selectedPlan.reset();
                tab.selectedResult = selection;
            } else if (selection - resultCount < tab.plans.size()) {
                if (tab.selectedPlan == selection - resultCount) return;
                tab.selectedPlan = selection - resultCount;
            } else return;
            self->showTab(page);
        }), this);
        g_signal_connect(closePlan, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            const auto page = gtk_notebook_get_current_page(GTK_NOTEBOOK(self->notebook));
            if (page < 0 || static_cast<size_t>(page) >= self->queryTabs.size()) return;
            auto& tab = self->queryTabs[page];
            if (!tab.selectedPlan) return;
            tab.plans.erase(tab.plans.begin() + *tab.selectedPlan);
            tab.selectedPlan.reset();
            self->showTab(page);
        }), this);
        g_signal_connect_swapped(newTab, "clicked", G_CALLBACK(+[](Workspace* w) { w->addTab(); }), this);
        g_signal_connect_swapped(removeTab, "clicked", G_CALLBACK(+[](Workspace* w) { w->closeTab(); }), this);
        g_signal_connect_swapped(details, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->queryDetails(false);
        }), this);
        g_signal_connect_swapped(saveSnippet, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->queryDetails(true);
        }), this);
        g_signal_connect_swapped(queryLibrary, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->showQueryLibrary();
        }), this);
        g_signal_connect_swapped(reopenButton, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->reopenTab();
        }), this);
        g_signal_connect_swapped(openFile, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->openSQLFile();
        }), this);
        g_signal_connect_swapped(saveFile, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->saveSQLFile();
        }), this);
        g_signal_connect_swapped(copyQueryRow, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->copySelectedRow();
        }), this);
        g_signal_connect_swapped(chartButton, "clicked", G_CALLBACK(+[](Workspace* w) { w->openNewChart(); }), this);
        g_signal_connect_swapped(savedChartsButton, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->showSavedCharts();
        }), this);
        g_signal_connect_swapped(moveTabLeft, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->moveActiveTab(-1);
        }), this);
        g_signal_connect_swapped(moveTabRight, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->moveActiveTab(1);
        }), this);
        g_signal_connect_swapped(writeToggle, "toggled", G_CALLBACK(+[](Workspace* w) {
            w->checkedRows.clear();
            w->renderResult();
        }), this);
        g_signal_connect_swapped(readOnlySQL, "toggled", G_CALLBACK(+[](Workspace* w) { w->updateControls(); }), this);
        g_signal_connect_swapped(stageInsert, "clicked", G_CALLBACK(+[](Workspace* w) { w->stage(ChangeKind::insert); }), this);
        g_signal_connect_swapped(stageUpdate, "clicked", G_CALLBACK(+[](Workspace* w) { w->stage(ChangeKind::update); }), this);
        g_signal_connect_swapped(stageDelete, "clicked", G_CALLBACK(+[](Workspace* w) { w->stage(ChangeKind::remove); }), this);
        g_signal_connect_swapped(reviewButton, "clicked", G_CALLBACK(+[](Workspace* w) { w->review(); }), this);
        g_signal_connect_swapped(extensions, "clicked", G_CALLBACK(+[](Workspace* w) {
            w->openExtensions();
        }), this);
        g_signal_connect_swapped(vectors, "clicked", G_CALLBACK(+[](Workspace* w) {
            w->openVectorLab();
        }), this);
        g_signal_connect(notebook, "switch-page", G_CALLBACK(+[](GtkNotebook*, GtkWidget*, guint page, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            self->showTab(page);
            self->queueSave();
        }), this);
        g_signal_connect(notebook, "page-reordered", G_CALLBACK(+[](GtkNotebook*, GtkWidget* child, guint page, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            auto& tabs = self->queryTabs;
            const auto editor = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(child));
            auto previous = std::ranges::find(tabs, editor, &QueryTab::editor);
            if (previous == tabs.end() || page >= tabs.size()) return;
            auto next = tabs.begin() + page;
            if (previous < next) std::rotate(previous, previous + 1, next + 1);
            else if (next < previous) std::rotate(next, previous, previous + 1);
            self->updateControls();
            self->queueSave();
        }), this);
        g_signal_connect(objects, "row-selected", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            self->selection = row ? gtk_list_box_row_get_index(row) : -1;
            self->updateControls();
            if (row && !self->restoringRelationSelection) self->inspect(RelationSection::rows);
        }), this);

        loadProfiles();
        loadLibrary();
        restoreDrafts(std::string{});
        if (!startupCheck) {
            try {
                const auto choice = store.appearance();
                applyAppearance(choice);
                gtk_drop_down_set_selected(GTK_DROP_DOWN(appearancePicker), static_cast<guint>(choice));
            } catch (const std::exception& error) {
                auto message = std::string("Using system appearance. Could not read the saved setting. ") + error.what();
                gtk_label_set_text(GTK_LABEL(status), message.c_str());
            }
        }
        gtk_label_set_text(GTK_LABEL(title), "Connect to PostgreSQL");
        updateControls();
        gtk_window_present(GTK_WINDOW(window));
        if (startupCheck) {
            g_idle_add(+[](gpointer data) -> gboolean {
                auto self = static_cast<Workspace*>(data);
                self->workspaceWritable = false;
                self->libraryWritable = false;
                self->restoreDrafts(SQLWorkspace{{{"Query 1", "SELECT 1"}, {"Query 2", "SELECT '雪'", true}}, 1, 3,
                    {{"SELECT 1", false, 1800000, 1, 38}}});
                self->workspaceWritable = true;
                self->closeTab();
                const bool retainedOnCloseFailure = self->queryTabs.size() == 2 && self->library.closed.empty();
                self->workspaceWritable = false;
                self->closeTab();
                bool closed = self->queryTabs.size() == 1 && !self->library.closed.empty() &&
                    self->library.closed.front().sql == "SELECT '雪'";
                self->reopenTab();
                closed = closed && retainedOnCloseFailure && !self->library.closed.empty() &&
                    self->library.closed.front().sql == "SELECT '雪'";
                auto inventory = self->showExtensionInventory({{"pg_trgm", "1.6", "1.6", "cowboy insights", "Text similarity", {}},
                    {"pg_cron", "", "1.6", "", "Scheduled jobs", {}}}, "");
                auto extensions = static_cast<ExtensionPanel*>(g_object_get_data(G_OBJECT(inventory), "extension-panel"));
                auto picker = GTK_DROP_DOWN(extensions->picker);
                gtk_drop_down_set_selected(picker, 1);
                bool gated = !gtk_widget_get_visible(extensions->insight) && !gtk_widget_get_visible(extensions->footprint);
                gtk_drop_down_set_selected(picker, 0);
                bool opens = gtk_widget_get_visible(extensions->insight) && gtk_widget_get_visible(extensions->footprint);
                g_signal_emit_by_name(extensions->insight, "clicked");
                auto windows = gtk_window_list_toplevels();
                bool workbench = false;
                for (auto node = windows; node; node = node->next) {
                    auto modal = GTK_WINDOW(node->data);
                    if (gtk_window_get_transient_for(modal) != GTK_WINDOW(inventory)) continue;
                    auto panel = static_cast<std::shared_ptr<InsightPanel>*>(g_object_get_data(G_OBJECT(modal), "extension-insight"));
                    workbench = panel && (*panel)->first && (*panel)->second &&
                        g_strcmp0(gtk_window_get_title(modal), "Text similarity") == 0;
                    gtk_window_destroy(modal);
                }
                g_list_free(windows);
                gtk_window_destroy(GTK_WINDOW(inventory));
                auto guide = self->showExtensionInventory({}, "", false);
                const auto guidePanel = static_cast<ExtensionPanel*>(g_object_get_data(G_OBJECT(guide), "extension-panel"));
                const bool offline = guidePanel->matches.size() == ExtensionGuide::entries().size() &&
                    guidePanel->matches.size() >= 80 && !gtk_widget_get_sensitive(guidePanel->reload) &&
                    !gtk_widget_get_visible(guidePanel->editable);
                gtk_drop_down_set_selected(GTK_DROP_DOWN(guidePanel->filter), 1);
                gtk_editable_set_text(GTK_EDITABLE(guidePanel->search), "TRIGRAM");
                const bool matchedGuide = guidePanel->matches.size() == 1 && guidePanel->selected() &&
                    guidePanel->selected()->name == "pg_trgm" && gtk_widget_get_visible(guidePanel->docs) &&
                    !gtk_widget_get_visible(guidePanel->insight) && !gtk_widget_get_visible(guidePanel->footprint) &&
                    !gtk_widget_get_visible(guidePanel->actions[0]);
                gtk_window_destroy(GTK_WINDOW(guide));
                auto laboratory = self->showVectorLab({{"public", "fixture", "embedding", "vector", "3", "", "fixture"}});
                auto laboratoryData = static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(laboratory), "vector-panel"));
                auto experiment = *laboratoryData;
                gtk_drop_down_set_selected(GTK_DROP_DOWN(experiment->display), 4);
                bool gatedExperiment = !gtk_widget_get_sensitive(experiment->quality);
                experiment->inspection.rows.rows = {{"Anchor", "[1,0,0]", "[null,null,\"a\"]", "[1]", "[1]"}};
                experiment->inspection.scopes.rows = {{"[null,null,\"a\"]", "Pipeline a"}, {"[null,null,\"b\"]", "Pipeline b"}};
                gtk_list_box_append(GTK_LIST_BOX(experiment->sample), label("Anchor"));
                gtk_list_box_select_row(GTK_LIST_BOX(experiment->sample), gtk_list_box_get_row_at_index(GTK_LIST_BOX(experiment->sample), 0));
                gtk_drop_down_set_selected(GTK_DROP_DOWN(experiment->targetSpace), 1);
                bool opensExperiment = gtk_widget_get_sensitive(experiment->quality) && gtk_widget_get_sensitive(experiment->loadMatches) &&
                    !gtk_widget_get_sensitive(experiment->compare) &&
                    g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(experiment->details)), "experiments") == 0;
                gtk_window_destroy(GTK_WINDOW(laboratory));
                const Relation focus{"public", "route_assignments"};
                const Relation audit{"public", "route_audit", "r", false};
                const Relation zone{"routes.archive", "route.zone"};
                auto relationships = self->showRelationships(focus, false, {{
                    {"previous_assignment_fk", focus, focus, "previous_assignment", "id"},
                    {"route_audit_assignment_fkey", audit, focus, "assignment", "id"},
                    {"route_zone_fk", focus, zone, "\"Zone A\", zone_b", "a, b"}
                }, false});
                auto diagram = static_cast<RelationshipDiagram*>(
                    g_object_get_data(G_OBJECT(relationships), "relationship-diagram"));
                gtk_range_set_value(GTK_RANGE(diagram->scale), 1.25);
                bool relationshipControls = diagram->cards.size() == 3 && diagram->edges.size() == 3 &&
                    diagram->zoom == 1.25 && gtk_drawing_area_get_content_width(GTK_DRAWING_AREA(diagram->canvas)) == 945 &&
                    g_strcmp0(gtk_widget_get_tooltip_text(diagram->cards.back()),
                              "Browse rows in routes.archive.route.zone") == 0;
                gtk_window_destroy(GTK_WINDOW(relationships));
                Result filterFixture;
                filterFixture.columns = {"id", "note"};
                const std::string jsonFixture = R"JSON({"count":9007199254740993,"count":1.00e+999,"text":"\u96ea\/🙂"})JSON";
                filterFixture.rows = {{"10", "NULL"}, {"2", "NULL"}, {"3", jsonFixture}};
                filterFixture.nullColumns = {{false, false}, {false, true}, {false, false}};
                self->show(std::move(filterFixture));
                self->selectedRow = 1;
                gtk_editable_set_text(GTK_EDITABLE(self->gridSearch), "null");
                bool filtered = self->visibleResultRows == std::vector<size_t>{0} && self->selectedRow == noRow;
                g_signal_emit_by_name(self->resetGridButton, "clicked");
                bool gridControls = filtered && self->visibleResultRows == std::vector<size_t>{0, 1, 2};
                auto resultScroll = gtk_widget_get_first_child(self->output);
                auto viewport = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(resultScroll));
                auto resultGrid = GTK_GRID(gtk_viewport_get_child(GTK_VIEWPORT(viewport)));
                auto columnToResize = gtk_grid_get_child_at(resultGrid, resultGridFirstDataColumn + 1, 0);
                std::unique_ptr<GListModel, decltype(&g_object_unref)> resizeControllers(
                    gtk_widget_observe_controllers(columnToResize), g_object_unref);
                bool resized = false;
                for (guint index = 0; index < g_list_model_get_n_items(resizeControllers.get()); ++index) {
                    std::unique_ptr<GObject, decltype(&g_object_unref)> controller(
                        G_OBJECT(g_list_model_get_item(resizeControllers.get(), index)), g_object_unref);
                    if (!GTK_IS_GESTURE_DRAG(controller.get())) continue;
                    g_signal_emit_by_name(controller.get(), "drag-begin", 800.0, 2.0);
                    g_signal_emit_by_name(controller.get(), "drag-update", 1000.0, 0.0);
                    int requested = 0;
                    gtk_widget_get_size_request(columnToResize, &requested, nullptr);
                    resized = requested == 800 && self->resultColumnWidth(1) == 800;
                    g_signal_emit_by_name(controller.get(), "drag-update", -1000.0, 0.0);
                    gtk_widget_get_size_request(columnToResize, &requested, nullptr);
                    resized = resized && requested == 80 && self->resultColumnWidth(1) == 80;
                    break;
                }
                gridControls = gridControls && resized;
                self->switchHome(false);
                const auto applyCellFilter = [&](size_t row) {
                    self->showCellMenu(row, 1, 40, 20);
                    auto actions = gtk_popover_get_child(GTK_POPOVER(self->cellMenu));
                    auto filter = gtk_widget_get_last_child(actions);
                    g_signal_emit_by_name(filter, "clicked");
                    const bool correct = self->cellMenu == nullptr && self->visibleResultRows == std::vector<size_t>{row};
                    g_signal_emit_by_name(self->resetGridButton, "clicked");
                    return correct;
                };
                gridControls = gridControls && applyCellFilter(0) && applyCellFilter(1);
                gridControls = gridControls && self->resultColumnWidth(1) == 80;
                auto cellWindow = self->inspectResultCell(2, 1);
                auto cellBody = gtk_window_get_child(GTK_WINDOW(cellWindow));
                auto modes = gtk_widget_get_next_sibling(gtk_widget_get_first_child(cellBody));
                if (GTK_IS_NOTEBOOK(modes)) {
                    auto rawPage = gtk_notebook_get_nth_page(GTK_NOTEBOOK(modes), 0);
                    auto rawEditor = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(rawPage));
                    auto formattedPage = gtk_notebook_get_nth_page(GTK_NOTEBOOK(modes), 1);
                    auto formattedEditor = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(formattedPage));
                    gridControls = gridControls && gtk_notebook_get_n_pages(GTK_NOTEBOOK(modes)) == 2 &&
                        self->editorContents(rawEditor) == jsonFixture &&
                        self->editorContents(formattedEditor) == "{\n  \"count\": 9007199254740993,\n  \"count\": 1.00e+999,\n"
                            R"JSON(  "text": "\u96ea\/🙂")JSON" "\n}" &&
                        !CellJsonPreview::format(R"JSON({"count":01})JSON") && !CellJsonPreview::format("[1,]");
                } else gridControls = false;
                gtk_window_destroy(GTK_WINDOW(cellWindow));
                Result reference;
                reference.rows = {{"shipment_depot", "public.depots", "SELECT * FROM public.depots WHERE code = 'DEN' LIMIT 100;"}};
                auto pickerWindow = self->showReferencePicker(reference);
                auto pickerBody = gtk_window_get_child(GTK_WINDOW(pickerWindow));
                auto pickerScroll = gtk_widget_get_first_child(pickerBody);
                auto pickerRows = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(pickerScroll));
                if (GTK_IS_VIEWPORT(pickerRows)) pickerRows = gtk_viewport_get_child(GTK_VIEWPORT(pickerRows));
                auto pickerRow = gtk_widget_get_first_child(pickerRows);
                auto openDraft = gtk_widget_get_last_child(pickerRow);
                g_signal_emit_by_name(openDraft, "clicked");
                bool referenceControls = self->queryTabs.size() == 3 &&
                    self->queryTabs.back().title == "Reference / public.depots" &&
                    self->editorContents(self->queryTabs.back().editor) == reference.rows[0][2] &&
                    self->queryTabs.back().result.rows.empty();
                self->closeTab();
                gtk_notebook_set_current_page(GTK_NOTEBOOK(self->notebook), 0);
                auto commandWindow = self->openCommands();
                auto commandSearch = gtk_widget_get_first_child(gtk_window_get_child(GTK_WINDOW(commandWindow)));
                gtk_editable_set_text(GTK_EDITABLE(commandSearch), "unmatched-command");
                gtk_editable_set_text(GTK_EDITABLE(commandSearch), "favorite query 2");
                g_signal_emit_by_name(commandSearch, "activate");
                const auto commandControls = gtk_notebook_get_current_page(GTK_NOTEBOOK(self->notebook)) == 1;
                const auto selectedEditor = self->queryTabs[1].editor;
                self->moveActiveTab(-1);
                bool tabOrder = self->queryTabs.front().editor == selectedEditor &&
                    self->queryTabs.front().favorite && gtk_notebook_get_current_page(GTK_NOTEBOOK(self->notebook)) == 0;
                self->moveActiveTab(1);
                tabOrder = tabOrder && self->queryTabs.back().editor == selectedEditor &&
                    gtk_notebook_get_current_page(GTK_NOTEBOOK(self->notebook)) == 1;
                Result chartFixture;
                chartFixture.columns = {"day", "total", "volume"};
                chartFixture.rows = {{"2026-01-01", "2", "3"}, {"2026-01-04", "8", "9"}};
                auto& chartTab = self->queryTabs[1];
                chartTab.batch = {Result{}, chartFixture};
                chartTab.selectedResult = 1;
                self->showTab(1);
                auto chartWindow = ResultChart::open(GTK_WINDOW(self->window), chartFixture, {}, 1, self->chartSave(chartTab.editor));
                auto chart = static_cast<ResultChart::View*>(g_object_get_data(G_OBJECT(chartWindow), "result-chart"));
                gtk_check_button_set_active(GTK_CHECK_BUTTON(chart->measures.at(2)), true);
                gtk_drop_down_set_selected(GTK_DROP_DOWN(chart->kind), static_cast<guint>(ResultChart::Kind::line));
                gtk_editable_set_text(GTK_EDITABLE(chart->title), "Saved shipment chart");
                gtk_drop_down_set_selected(GTK_DROP_DOWN(chart->colors), static_cast<guint>(ResultChart::Palette::ocean));
                const bool chartControls = chart->data.axis == ResultChart::Axis::time && chart->data.points.size() == 4 &&
                    chart->data.points[1].x - chart->data.points[0].x == 259'200 && gtk_widget_get_sensitive(chart->svg);
                auto chartFooter = gtk_widget_get_last_child(gtk_window_get_child(GTK_WINDOW(chartWindow)));
                g_signal_emit_by_name(gtk_widget_get_last_child(chartFooter), "clicked");
                const bool chartSaved = chartTab.charts.size() == 1 && chartTab.charts.front().resultSet == 1 &&
                    chartTab.charts.front().title == "Saved shipment chart" &&
                    chartTab.charts.front().palette == ResultChart::Palette::ocean &&
                    chartTab.charts.front().measures.size() == 2 && self->chartResult(chartTab, 1).has_value() &&
                    !self->chartResult(chartTab, 0).has_value() && gtk_widget_get_sensitive(self->savedChartsButton);
                bool chartRebound = false;
                if (chartSaved) {
                    std::swap(chartFixture.columns[1], chartFixture.columns[2]);
                    for (auto& row : chartFixture.rows) std::swap(row[1], row[2]);
                    auto reopened = ResultChart::open(GTK_WINDOW(self->window), chartFixture, chartTab.charts.front());
                    auto view = static_cast<ResultChart::View*>(g_object_get_data(G_OBJECT(reopened), "result-chart"));
                    chartRebound = view->data.points.size() == 4 && view->data.points.front().series == "total" &&
                        view->data.points.front().value == 2;
                    gtk_window_destroy(GTK_WINDOW(reopened));
                    chartFixture.columns[1] = "new_value";
                    auto unavailable = ResultChart::open(GTK_WINDOW(self->window), chartFixture, chartTab.charts.front());
                    view = static_cast<ResultChart::View*>(g_object_get_data(G_OBJECT(unavailable), "result-chart"));
                    chartRebound = chartRebound && view->data.message.starts_with("Missing columns: volume") &&
                        !gtk_widget_get_sensitive(view->svg);
                    gtk_window_destroy(GTK_WINDOW(unavailable));
                }
                self->startupPassed = self->queryTabs.size() == 2 &&
                    closed && self->queryTabs.back().favorite &&
                    self->editorContents(self->queryTabs.back().editor) == "SELECT '雪'" &&
                    gtk_notebook_get_current_page(GTK_NOTEBOOK(self->notebook)) == 1 &&
                    self->history.size() == 1 && gated && opens && workbench && offline && matchedGuide && gatedExperiment && opensExperiment &&
                    relationshipControls && gridControls && referenceControls && commandControls && chartControls &&
                    chartSaved && chartRebound && tabOrder && self->verifyStartupConnectionLibrary() &&
                    self->verifyStartupConnectionEditor() && self->verifyStartupActivity() && self->verifyStartupRowEditor();
                auto& planTab = self->queryTabs.back();
                planTab.plans = {
                    std::make_shared<PostgresPlan>(R"JSON([{"Plan":{"Node Type":"Result","Plan Rows":1,"Total Cost":0.01}}])JSON"),
                    std::make_shared<PostgresPlan>(R"JSON([{"Plan":{"Node Type":"Nested Loop","Plan Rows":4,"Total Cost":3.5,"Plans":[{"Node Type":"Seq Scan","Relation Name":"fixture","Plan Rows":2,"Total Cost":1.4}]}}])JSON")};
                planTab.selectedPlan = 1;
                self->showTab(1);
                bool planControls = gtk_widget_get_visible(self->planHost) && !gtk_widget_get_visible(self->rowPreview);
                auto pane = gtk_widget_get_first_child(self->planHost);
                auto split = pane ? gtk_widget_get_last_child(pane) : nullptr;
                if (GTK_IS_PANED(split)) {
                    auto tree = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(gtk_paned_get_start_child(GTK_PANED(split))));
                    auto selection = GTK_SINGLE_SELECTION(gtk_list_view_get_model(GTK_LIST_VIEW(tree)));
                    auto inspector = gtk_paned_get_end_child(GTK_PANED(split));
                    auto actions = gtk_widget_get_first_child(inspector);
                    auto copyPlan = gtk_widget_get_last_child(actions);
                    auto detailScroll = gtk_widget_get_last_child(inspector);
                    auto details = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(detailScroll));
                    gtk_single_selection_set_selected(selection, 1);
                    const auto detail = self->editorContents(details);
                    gtk_single_selection_set_selected(selection, GTK_INVALID_LIST_POSITION);
                    planControls = planControls && GTK_IS_BUTTON(copyPlan) &&
                        g_strcmp0(gtk_button_get_label(GTK_BUTTON(copyPlan)), "Copy JSON") == 0 &&
                        gtk_widget_get_sensitive(copyPlan) && detail.find("\"Seq Scan\"") != std::string::npos &&
                        detail.find("\"Plans\"") == std::string::npos &&
                        self->editorContents(details).find("\"Plans\"") != std::string::npos;
                } else planControls = false;
                auto outputPicker = GTK_DROP_DOWN(self->resultPicker);
                planControls = planControls && gtk_drop_down_get_selected(outputPicker) == 3 &&
                    gtk_widget_get_visible(self->closePlan);
                gtk_drop_down_set_selected(outputPicker, 1);
                planControls = planControls && self->displayed.rows == planTab.batch[1].rows &&
                    !gtk_widget_get_visible(self->planHost) && gtk_widget_get_visible(self->rowPreview);
                gtk_drop_down_set_selected(outputPicker, 2);
                planControls = planControls && planTab.selectedPlan == 0 && gtk_widget_get_visible(self->planHost);
                g_signal_emit_by_name(self->closePlan, "clicked");
                self->startupPassed = self->startupPassed && planControls && !planTab.selectedPlan && planTab.plans.size() == 1 &&
                    planTab.plans.front()->roots.front().label == "Nested Loop" && self->displayed.rows == planTab.batch[1].rows;
                if (!self->startupPassed) g_printerr("PostgreSQL workspace control regression.\n");
                auto draftLab = self->showVectorLab({{"public", "draft_fixture", "embedding", "sparsevec", "5000", "", "vector_schema"}});
                auto draftPanel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(draftLab), "vector-panel"));
                const bool draftControls = gtk_widget_get_visible(draftPanel->draftIndex) &&
                    !gtk_widget_is_sensitive(draftPanel->load) && !gtk_widget_is_sensitive(draftPanel->health);
                const auto beforeDraft = self->queryTabs.size();
                g_signal_emit_by_name(draftPanel->draftIndex, "clicked");
                self->startupPassed = self->startupPassed && draftControls && self->queryTabs.size() == beforeDraft + 1 &&
                    self->queryTabs.back().title == "Index draft_fixture.embedding" &&
                    self->editorContents(self->queryTabs.back().editor).find("\"vector_schema\".\"sparsevec_cosine_ops\"") != std::string::npos &&
                    self->queryTabs.back().batch.empty() && !self->busy;
                if (self->queryTabs.size() > beforeDraft) self->closeTab();
                self->switchHome(true);
                auto recent = gtk_widget_get_first_child(self->homeRecentQueries);
                self->startupPassed = self->startupPassed && GTK_IS_BUTTON(recent) &&
                    g_strcmp0(gtk_button_get_label(GTK_BUTTON(recent)), "SELECT 1") == 0 &&
                    gtk_stack_get_visible_child(GTK_STACK(self->mainPages)) == self->homePage;
                const auto checkReopen = [&](GtkWidget* workspace, const char* key, auto reopen) {
                    if (!workspace || !gtk_widget_get_visible(workspace) || !gtk_window_get_hide_on_close(GTK_WINDOW(workspace))) {
                        g_printerr("Engine window did not support reopening: %s\n", key);
                        self->startupPassed = false;
                        return;
                    }
                    auto view = g_object_get_data(G_OBJECT(workspace), key);
                    gtk_window_close(GTK_WINDOW(workspace));
                    const bool retained = view && !gtk_widget_get_visible(workspace) && (self->*reopen)() == workspace &&
                        gtk_widget_get_visible(workspace) && g_object_get_data(G_OBJECT(workspace), key) == view;
                    if (!retained) g_printerr("Engine workspace did not survive reopening: %s\n", key);
                    self->startupPassed = self->startupPassed && retained;
                    gtk_window_close(GTK_WINDOW(workspace));
                };
                const auto awaitEngineOperation = [](auto pending) {
                    const auto deadline = g_get_monotonic_time() + 3 * G_TIME_SPAN_SECOND;
                    while (pending() && g_get_monotonic_time() < deadline) {
                        if (!g_main_context_iteration(nullptr, false)) g_usleep(1000);
                    }
                    return !pending();
                };
                auto mongo = self->openMongoWorkspace();
                self->startupPassed = self->startupPassed && mongo && gtk_widget_get_visible(mongo);
                if (mongo) {
                    auto view = static_cast<MongoView*>(g_object_get_data(G_OBJECT(mongo), "mongo-workspace"));
                    const bool controls = view && view->verifyWorkspaceControls();
                    self->startupPassed = self->startupPassed && controls;
                    if (const auto fixture = g_getenv("DBCOWBOY_STARTUP_MONGO_URI")) {
                        const bool read = controls && view->verifyLiveAggregation(awaitEngineOperation, fixture);
                        if (!read) g_printerr("MongoDB live aggregation regression.\n");
                        self->startupPassed = self->startupPassed && read;
                    }
                }
                checkReopen(mongo, "mongo-workspace", &Workspace::openMongoWorkspace);
                auto redis = self->openRedisWorkspace();
                self->startupPassed = self->startupPassed && redis && gtk_widget_get_visible(redis);
                if (redis) {
                    auto view = static_cast<RedisView*>(g_object_get_data(G_OBJECT(redis), "redis-workspace"));
                    const bool controls = view && view->verifyHashCommandPreview();
                    self->startupPassed = self->startupPassed && controls;
                    if (const auto fixture = g_getenv("DBCOWBOY_STARTUP_REDIS_URI")) {
                        const bool read = controls && view->verifyLivePatterns(awaitEngineOperation, fixture);
                        if (!read) g_printerr("Redis live pattern regression.\n");
                        self->startupPassed = self->startupPassed && read;
                    }
                }
                checkReopen(redis, "redis-workspace", &Workspace::openRedisWorkspace);
                auto sqlite = self->openSqliteWorkspace();
                if (const auto fixture = g_getenv("DBCOWBOY_STARTUP_SQLITE_FILE")) {
                    auto view = sqlite ? static_cast<SqliteView*>(g_object_get_data(G_OBJECT(sqlite), "sqlite-workspace")) : nullptr;
                    const bool passed = view && view->verifyLiveWorkspace(awaitEngineOperation, fixture,
                        g_getenv("DBCOWBOY_STARTUP_SQLITE_FAULTY_FILE"));
                    if (!passed) g_printerr("SQLite live file workspace regression.\n");
                    self->startupPassed = self->startupPassed && passed;
                }
                checkReopen(sqlite, "sqlite-workspace", &Workspace::openSqliteWorkspace);
                auto mysql = self->openMySqlWorkspace();
                if (mysql) {
                    auto view = static_cast<MySqlView*>(g_object_get_data(G_OBJECT(mysql), "mysql-workspace"));
                    const auto verified = view && view->verifyRejectedSwitch(awaitEngineOperation);
                    if (!verified) g_printerr("MySQL connection switch regression.\n");
                    self->startupPassed = self->startupPassed && verified;
                    const std::pair<const char*, bool> scopes[] = {
                        {"DBCOWBOY_STARTUP_MYSQL_URI", false}, {"DBCOWBOY_STARTUP_MARIADB_URI", true}
                    };
                    for (const auto& [variable, mariaDB] : scopes) {
                        if (const auto fixture = g_getenv(variable)) {
                            const bool passed = verified && view->verifyLiveWorkspace(awaitEngineOperation, fixture, mariaDB);
                            if (!passed) g_printerr("%s live workspace regression.\n", mariaDB ? "MariaDB" : "MySQL");
                            self->startupPassed = self->startupPassed && passed;
                        }
                    }
                }
                checkReopen(mysql, "mysql-workspace", &Workspace::openMySqlWorkspace);
                auto arango = self->openArangoWorkspace();
                self->startupPassed = self->startupPassed && arango && gtk_widget_get_visible(arango);
                if (arango) {
                    auto view = static_cast<ArangoView*>(g_object_get_data(G_OBJECT(arango), "arango-workspace"));
                    const auto graph = view && view->verifyGraphNavigation();
                    const auto switchRetained = graph && view->verifyRejectedSwitch(awaitEngineOperation);
                    if (!graph) g_printerr("ArangoDB graph navigation regression.\n");
                    else if (!switchRetained) g_printerr("ArangoDB connection switch regression.\n");
                    self->startupPassed = self->startupPassed && graph && switchRetained;
                    if (const auto fixture = g_getenv("DBCOWBOY_STARTUP_ARANGO_URI")) {
                        const auto followed = switchRetained && view->verifyLiveEdge(awaitEngineOperation, fixture);
                        if (!followed) g_printerr("ArangoDB live edge navigation regression.\n");
                        self->startupPassed = self->startupPassed && followed;
                    }
                }
                checkReopen(arango, "arango-workspace", &Workspace::openArangoWorkspace);
                auto cql = self->openCqlWorkspace();
                self->startupPassed = self->startupPassed && cql && gtk_widget_get_visible(cql);
                if (cql) {
                    auto view = static_cast<CqlView*>(g_object_get_data(G_OBJECT(cql), "cql-workspace"));
                    const auto verified = view && view->verifyWorkspaceControls(awaitEngineOperation);
                    if (!verified) g_printerr("CQL workspace control regression.\n");
                    self->startupPassed = self->startupPassed && verified;
                    if (const auto fixture = g_getenv("DBCOWBOY_STARTUP_CQL_URI")) {
                        const auto paged = verified && view->verifyPaging(awaitEngineOperation, fixture);
                        if (!paged) g_printerr("CQL workspace paging regression.\n");
                        self->startupPassed = self->startupPassed && paged;
                    }
                }
                checkReopen(cql, "cql-workspace", &Workspace::openCqlWorkspace);
                self->switchHome(false);
                const auto relationalGrid = self->verifyStartupRelationalGrid();
                if (!relationalGrid) g_printerr("Relational grid projection regression.\n");
                self->startupPassed = self->startupPassed && self->verifyStartupMultiDelete() && self->verifyStartupWriteGrants() && self->verifyStartupSessionLog() &&
                    self->verifyStartupWindowPlacement() && self->verifyStartupAppearance() && self->verifyStartupSQLHighlight() &&
                    self->verifyStartupDocumentCommands() && relationalGrid && self->verifyStartupObjectExplorer();
                self->verifyStartupRelationRestore();
                return G_SOURCE_REMOVE;
            }, this);
        }
    }
};

void checkCredentialCommit(const std::string& directory, const SavedConnection& profile) {
    WorkspaceStore store(directory + "/credential-fixture");
    store.saveProfiles({profile});
    const auto blocked = directory + "/blocked-credential-fixture";
    if (!g_file_set_contents(blocked.c_str(), "", 0, nullptr))
        throw std::runtime_error("Could not prepare the blocked profile store fixture.");
    auto replacement = profile;
    replacement.sshSecretId = "0615a7ff-a2f3-4583-bb9f-a183ac1aaff4";
    const auto oldKeys = profile.credentialKeys();
    auto available = oldKeys;
    auto write = [&](const auto& key, const auto&) { available.push_back(key); };
    auto remove = [&](const auto& key) { std::erase(available, key); };
    bool failedWrite = false;
    try {
        WorkspaceStore(blocked).saveProfiles({replacement}, {{replacement.sshSecretKey(), "new fixture secret"}},
            oldKeys, write, remove);
    } catch (const std::runtime_error&) { failedWrite = true; }
    if (!failedWrite || available != oldKeys || store.profiles().at(0).credentialKeys() != oldKeys)
        throw std::runtime_error("A rejected profile write changed the previously saved credentials.");
    const auto removed = store.saveProfiles({replacement}, {{replacement.sshSecretKey(), "new fixture secret"}},
        oldKeys, write, [&](const auto& key) {
            if (store.profiles().at(0).sshSecretKey() == replacement.sshSecretKey()) remove(key);
        });
    if (!removed || available != replacement.credentialKeys())
        throw std::runtime_error("Credential rotation did not preserve referenced keys and retire the old SSH secret.");
    const auto cleared = store.saveProfiles({}, {}, replacement.credentialKeys(), write, [&](const auto& key) {
        if (key == profile.passwordKey()) throw std::runtime_error("Fixture keyring is locked.");
        remove(key);
    });
    if (cleared || !store.profiles().empty() || available != std::vector{profile.passwordKey()})
        throw std::runtime_error("A credential cleanup failure rolled back a committed profile removal.");
}

void checkWorkspace() {
    GError* error = nullptr;
    std::unique_ptr<char, decltype(&g_free)> path(g_dir_make_tmp("dbcowboy-store-XXXXXX", &error), g_free);
    if (!path) {
        std::string message = error->message;
        g_error_free(error);
        throw std::runtime_error(message);
    }
    struct Cleanup {
        const char* path;
        ~Cleanup() {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    } fixture{path.get()};
    WorkspaceStore store(path.get());
    if (store.windowPlacement() != WindowPlacement{})
        throw std::runtime_error("A new workspace did not open with the default window placement.");
    const WindowPlacement resized{1220, 810, true};
    store.saveWindowPlacement(resized);
    store.saveWindowPlacement({0, 810, false});
    if (WorkspaceStore(path.get()).windowPlacement() != resized)
        throw std::runtime_error("Window placement did not persist or was replaced by an invalid size.");
    if (store.appearance() != WorkspaceAppearance::system)
        throw std::runtime_error("A workspace with no appearance preference must follow the system.");
    for (size_t index = 0; index < appearanceKeys.size(); ++index) {
        const auto choice = static_cast<WorkspaceAppearance>(index);
        store.saveAppearance(choice);
        if (WorkspaceStore(path.get()).appearance() != choice)
            throw std::runtime_error("The appearance preference did not persist.");
    }
    auto safe = Database::savedAddress("postgresql://cowboy:fixture-secret@localhost:5432/outfitters?sslmode=verify-full");
    SavedConnection first{"5e879c4e-0ae6-4fe3-8d1f-d3eb155f1f61", "Lab", safe, true, true};
    first.ssh = SshSettings{"bastion.example", "cowboy", "/tmp/fixture-key", "dbcowboy ssh-ed25519 fixture-key", 2222, true};
    first.favorite = true;
    first.tag = "Ångström";
    first.lastConnected = 123;
    first.passwordId = "55af7867-6018-4b19-8b17-fcb0c25cabba";
    first.sshSecretId = "cf947768-64e8-4b1b-ac13-fa07a41f2ca2";
    first.startsReadOnly = false;
    SavedConnection second{"5e879c4e-0ae6-4fe3-8d1f-d3eb155f1f62", "Another", safe};
    second.lastConnected = 456;
    store.saveProfiles({first, second});
    checkCredentialCommit(path.get(), first);
    VectorInvestigation savedVector{"d965fe44-9350-4726-9483-347deb350ef1", "Investigation 雪", "public", "records", "embedding", "[null,null,\"fixture\"]", "Filter 雪", 3, 1,
        VectorBookmark{{"id", "tenant"}, "[14, \"hello\"]"}, VectorBookmark{{"id", "tenant"}, "[20, \"hello\"]"}, false, "linked:title", "row:category",
        VectorRankedSearch{VectorBookmark{{"id", "tenant"}, "[26, \"hello\"]"}, "[null,null,\"fixture\"]", "Ranked 雪", 1}};
    store.saveVectorInvestigations(first.id, {savedVector, {savedVector}});
    ResultChart::Definition chart;
    chart.id = "6ba7b810-9dad-41d1-80b4-00c04fd430c8";
    chart.resultSet = 1;
    chart.kind = ResultChart::Kind::line;
    chart.axis = ResultChart::Axis::time;
    chart.category = ResultChart::ColumnRef{"day"};
    chart.measures = {{"Value", 1}};
    chart.title = "Shipments 雪";
    chart.unit = "USD";
    chart.palette = ResultChart::Palette::ocean;
    chart.legend = false;
    const RelationBookmark previous{"Route.Archive", "Zone.雪", RelationSection::indexes};
    store.saveWorkspace(first.id, {{{"Query 2", "SELECT '雪';\n", true, {chart}}}, 0, 3,
        {{"SELECT 1", false, 1800000, 1, 38}, {"SELECT 2", true}}, previous});
    store.saveWorkspace("", {{{"Scratch", "SELECT 5"}}, 0, 2, {{"SELECT 5", false}}});
    store.saveQueryLibrary({{{"Shipments", "select * from shipments"}}, {{"Closed tab", "SELECT 9", true, {chart}}}});
    WorkspaceStore reopened(path.get());
    auto profiles = reopened.profiles();
    const auto copy = ConnectionLibrary::duplicate(first);
    auto changedBastion = first.ssh;
    changedBastion->hostKey.clear();
    auto session = first;
    session.setPasswordPolicy(ProfilePasswordPolicy::session);
    SessionProfilePasswords sessionPasswords;
    sessionPasswords.remember("fixture-password", session, session.address, session.ssh);
    auto renamed = session;
    renamed.name = "Renamed";
    auto relocated = session;
    relocated.address += "&application_name=changed";
    if (sessionPasswords.password(&renamed, renamed.address, renamed.ssh) != "fixture-password" ||
        !sessionPasswords.password(&relocated, relocated.address, relocated.ssh).empty() ||
        !sessionPasswords.password(&session, session.address, changedBastion).empty() ||
        !sessionPasswords.password(&first, first.address, first.ssh).empty() ||
        ConnectionLibrary::duplicate(session).passwordPolicy() != ProfilePasswordPolicy::ask)
        throw std::runtime_error("Session passwords escaped the original connection profile or route.");
    sessionPasswords.remove(session.id);
    auto sessionInStore = second;
    sessionInStore.setPasswordPolicy(ProfilePasswordPolicy::session);
    store.saveProfiles({first, sessionInStore});
    const auto restoredSession = reopened.profiles().back();
    if (!sessionPasswords.password(&session, session.address, session.ssh).empty() ||
        restoredSession.passwordPolicy() != ProfilePasswordPolicy::session || restoredSession.rememberPassword ||
        !SessionProfilePasswords{}.password(&restoredSession, restoredSession.address, restoredSession.ssh).empty())
        throw std::runtime_error("Session password policy or removal did not round-trip safely.");
    if (profiles.size() != 2 || !profiles.front().favorite || profiles.front().tag != first.tag ||
        profiles.front().lastConnected != 123 || profiles.back().lastConnected != 456 ||
        copy.id == first.id || copy.name != "Lab copy" || copy.favorite || copy.lastConnected ||
        copy.passwordKey() != copy.id || profiles.front().passwordKey() != first.passwordId ||
        profiles.back().passwordKey() != second.id ||
        copy.sshSecretKey() != copy.id + ":ssh" || profiles.front().sshSecretKey() != first.sshSecretId + ":ssh" ||
        profiles.back().sshSecretKey() != second.id + ":ssh" || !copy.usesRouteOf(first) || second.usesRouteOf(first) ||
        first.acceptsRoute(changedBastion) || !profiles.front().allowsReviewedWrites(first.ssh) ||
        profiles.front().allowsReviewedWrites(changedBastion) || profiles.back().allowsReviewedWrites(std::nullopt) ||
        copy.rememberPassword || !copy.ssh || copy.ssh->rememberSecret ||
        ConnectionLibrary::ordered({second, first}) != std::vector<size_t>{1, 0} ||
        ConnectionLibrary::ordered(profiles, "ång outfitters") != std::vector<size_t>{0} ||
        Database::profileEndpoint("postgresql://cowboy:fixture-secret@localhost/outfitters").find("fixture-secret") != std::string::npos)
        throw std::runtime_error("Connection library ordering, filtering, or duplication did not match.");
    auto vectors = reopened.vectorInvestigations(first.id);
    auto unrelatedVectors = reopened.vectorInvestigations(second.id);
    if (vectors.last != savedVector || vectors.saved != std::vector<VectorInvestigation>{savedVector} ||
        unrelatedVectors.last || !unrelatedVectors.saved.empty()) throw std::runtime_error("Saved vector investigations did not stay with their profile.");
    auto workspace = reopened.workspace(first.id);
    auto scratch = reopened.workspace("");
    auto library = reopened.queryLibrary();
    if (profiles.size() != 2 || profiles.front().id != first.id || !profiles.front().production || profiles.back().production ||
            !profiles.front().rememberPassword || profiles.back().rememberPassword || !Database::urlPassword(safe).empty() ||
            !profiles.front().ssh || profiles.front().ssh->host != "bastion.example" || profiles.front().ssh->port != 2222 ||
            !profiles.front().ssh->rememberSecret || profiles.back().ssh ||
            Database::urlPassword("postgresql://cowboy:fixture%21secret@localhost/outfitters") != "fixture!secret" ||
            safe.find("fixture-secret") != std::string::npos || safe.find("sslmode=verify-full") == std::string::npos ||
            !workspace || workspace->nextTitle != 3 || workspace->drafts.size() != 1 ||
            workspace->drafts.front().sql != "SELECT '雪';\n" || !workspace->drafts.front().favorite ||
            workspace->drafts.front().charts != std::vector{chart} ||
            workspace->lastRelation != previous || !scratch || scratch->lastRelation ||
            workspace->preferredOutput() != WorkspaceOutput::table || scratch->preferredOutput() != WorkspaceOutput::query ||
            chart.measures.front().index({"Value", "day", "Value"}) != 2 ||
            chart.measures.front().index({"Value", "day"}) != std::string::npos ||
            workspace->history.size() != 2 || workspace->history.front().sql != "SELECT 1" ||
            workspace->history.front().rows != 1 || workspace->history.front().timestamp != 1800000 ||
            workspace->history.front().elapsedMilliseconds != 38 || workspace->history.back().elapsedMilliseconds ||
            workspace->history.back().rows != -1 || workspace->history.back().timestamp != 0 ||
            reopened.workspace(second.id) || scratch->drafts.size() != 1 ||
            scratch->drafts.front().sql != "SELECT 5" || library.snippets.size() != 1 ||
            library.snippets.front().title != "Shipments" || library.closed.size() != 1 ||
            library.closed.front().title != "Closed tab" || !library.closed.front().favorite ||
            library.closed.front().charts != std::vector{chart})
        throw std::runtime_error("Saved connection or SQL workspace did not round-trip.");
    const auto scratchHistory = reopened.otherQueryHistories(first.id);
    const auto profileHistory = reopened.otherQueryHistories("");
    if (scratchHistory.size() != 1 || !scratchHistory.front().profileId.empty() ||
        scratchHistory.front().entries.front().sql != "SELECT 5" ||
        profileHistory.size() != 1 || profileHistory.front().profileId != first.id)
        throw std::runtime_error("Cross-connection history lost its workspace scope.");
    store.clearStoredQueryHistory(first.id);
    auto cleared = reopened.workspace(first.id);
    auto untouched = reopened.workspace("");
    if (!cleared || !cleared->history.empty() || cleared->drafts.front().sql != "SELECT '雪';\n" ||
        !untouched || untouched->history.size() != 1 || !reopened.otherQueryHistories("").empty())
        throw std::runtime_error("Clearing query history did not preserve drafts and other workspaces.");
    for (auto output : {WorkspaceOutput::query, WorkspaceOutput::table, WorkspaceOutput::activity, WorkspaceOutput::vectorLab}) {
        cleared->lastOutput = output;
        store.saveWorkspace(first.id, *cleared);
        const auto saved = reopened.workspace(first.id);
        if (!saved || saved->preferredOutput() != output || saved->lastRelation != previous)
            throw std::runtime_error("Remembering the workspace destination lost the saved table bookmark.");
    }
}

void checkProfilePasswords(const std::string& uri, const std::string& password) {
    std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free), other(g_uuid_string_random(), g_free);
    try {
        ProfilePasswords::write(id.get(), "fixture-雪-previous");
        if (ProfilePasswords::read(id.get()) != "fixture-雪-previous" || ProfilePasswords::read(other.get()))
            throw std::runtime_error("Desktop keyring lookup or profile isolation failed.");
        ProfilePasswords::write(id.get(), password);
        auto updated = ProfilePasswords::read(id.get());
        const auto address = Database::savedAddress(uri);
        if (updated != password || Workspace::profileCredential(address, "explicit-override", id.get()) != "explicit-override" ||
            Database(address, Workspace::profileCredential(address, "", id.get())).query("SELECT 1").rows !=
            std::vector<std::vector<std::string>>{{"1"}})
            throw std::runtime_error("The updated desktop keyring credential did not connect to PostgreSQL.");
        ProfilePasswords::remove(id.get());
        ProfilePasswords::remove(id.get());
        if (ProfilePasswords::read(id.get())) throw std::runtime_error("Desktop keyring password removal failed.");
        try {
            Workspace::profileCredential(address, "", id.get());
            throw std::runtime_error("A missing remembered password was accepted.");
        } catch (const std::runtime_error& error) {
            if (std::string_view(error.what()).find("keyring item is missing") == std::string_view::npos) throw;
        }
    } catch (...) {
        try { ProfilePasswords::remove(id.get()); } catch (const std::exception&) {}
        throw;
    }
}

void checkRestrictedDiscovery(const std::string& uri) {
    const auto base = Database::savedAddress(uri);
    auto fields = Database::connectionFields(base);
    const std::string credential = "cowboy-discovery-fixture";
    fields.user = "dbcowboy_restricted";
    const auto address = Database::connectionAddress(fields, base);
    auto restricted = Database(address, credential);
    fields.user = "dbcowboy_empty";
    auto empty = Database(Database::connectionAddress(fields, base), credential);
    const auto catalogue = restricted.query(Database::catalogue, 2000);
    const auto overview = restricted.query(Database::overview, 1);
    const auto emptyOverview = empty.query(Database::overview, 1);
    const auto insights = restricted.homeSnapshot();
    const auto emptyInsights = empty.homeSnapshot();
    const auto vectorFixture = g_strcmp0(g_getenv("DBCOWBOY_TEST_VECTOR"), "1") == 0;
    std::vector<std::pair<std::string, std::string>> expectedRelations{{"cowboy_visible", "child"},
        {"cowboy_visible", "column_only"}, {"cowboy_visible", "parent"}}, expectedLimitedRelations;
    if (vectorFixture) {
        expectedRelations.emplace_back("public", "dbcowboy_vector_lab");
        expectedLimitedRelations.emplace_back("public", "dbcowboy_vector_lab");
    }
    const auto names = [](const Result& result) {
        std::vector<std::pair<std::string, std::string>> listed;
        for (const auto& row : result.rows) listed.emplace_back(row[0], row[1]);
        return listed;
    };
    if (names(catalogue) != expectedRelations || names(empty.query(Database::catalogue, 2)) != expectedLimitedRelations ||
        empty.query("SELECT current_user", 1).rows !=
        std::vector<std::vector<std::string>>{{"dbcowboy_empty"}} ||
        overview.rows.front()[3] != std::to_string(expectedRelations.size()) ||
        emptyOverview.rows.front()[3] != std::to_string(expectedLimitedRelations.size()) ||
        !insights.largest || insights.largest->rows.size() != 2 || !insights.idle || !insights.extensions ||
        !emptyInsights.largest || !emptyInsights.largest->rows.empty())
        throw std::runtime_error("A restricted role lost its usable session or discovered unreadable tables.");
    const auto completions = restricted.completions("discovery");
    if (completions.rows.size() != 1 || completions.rows.front()[0] != "cowboy_visible.column_only.discovery_hint" ||
        !restricted.completions("withheld").rows.empty() ||
        !restricted.completions("withheld", "column_only").rows.empty())
        throw std::runtime_error("Restricted SQL completion did not honor column grants.");
    const Relation columnOnly{"cowboy_visible", "column_only"};
    const auto projection = restricted.browse(columnOnly);
    const auto columnMetadata = restricted.inspect(columnOnly, RelationSection::columns);
    const auto draft = Database::tableDraft(columnOnly, restricted.readableProjection(columnOnly));
    if (!projection.partialProjection || projection.columns != std::vector<std::string>{"discovery_hint"} ||
        projection.rows != std::vector<std::vector<std::string>>{{"available"}} || !projection.primaryKey.empty() ||
        !projection.snapshots.empty() || projection.rowEditAccess != RowEditAccess{false, false, false} ||
        columnMetadata.rows.size() != 1 || columnMetadata.rows[0][0] != "discovery_hint" ||
        restricted.query(draft).rows != projection.rows)
        throw std::runtime_error("Column-only table browsing did not match the connected role's read grants.");
    const Relation child{"cowboy_visible", "child"};
    const auto browsed = restricted.browse(child);
    const auto readOnly = restricted.browse({"cowboy_visible", "parent"});
    const auto fieldsForUpdate = restricted.editableColumns(child, false);
    if (browsed.rowEditAccess != RowEditAccess{true, true, false} ||
        readOnly.rowEditAccess != RowEditAccess{false, false, false} ||
        fieldsForUpdate.size() != 1 || fieldsForUpdate.front().name != "visible_id")
        throw std::runtime_error("Row-edit controls or fields did not reflect the connected role's PostgreSQL grants.");
    const auto graph = restricted.relationshipGraph(child, true);
    const auto keys = restricted.inspect(child, RelationSection::foreignKeys);
    const auto drafts = restricted.referenceDrafts(child, R"({"visible_id":"1","hidden_id":"99"})");
    const auto visible = [](const Result& value) { return value.rows.size() == 1 && value.rows.front()[0] == "visible_link"; };
    if (browsed.rows.size() != 1 || browsed.rows.front()[0] != "10" ||
        !visible(graph) || !visible(keys) || !visible(drafts))
        throw std::runtime_error("Restricted table discovery showed a relationship to an inaccessible schema.");
    if (g_strcmp0(g_getenv("DBCOWBOY_TEST_VECTOR"), "1") == 0) {
        const auto vectors = restricted.vectorInventory();
        const auto footprint = restricted.extensionFootprint("vector");
        if (footprint.columns.rows.size() != 1 || footprint.columns.rows.front()[0] != "public.dbcowboy_vector_lab" ||
            footprint.columns.rows.front()[1] != "embedding" || !footprint.indexes.rows.empty())
            throw std::runtime_error("The extension footprint exposed unreadable vector columns or indexes.");
        if (vectors.size() != 1 || vectors.front().column != "embedding" || !empty.vectorInventory().empty() ||
            overview.rows.front()[4] != "1" || emptyOverview.rows.front()[4] != "0")
            throw std::runtime_error("Vector discovery failed to honor read access to the column and type.");
        const auto sample = Database(address, credential).vectorInspect(vectors.front(), "", "", nullptr, "row:model");
        if (sample.rows.rows.empty() || !sample.appliedLabel.empty() || sample.labels.size() != 2 ||
            sample.labels[0].first != "row:id" || sample.labels[1].first != "row:label")
            throw std::runtime_error("Vector Lab did not preserve a column-scoped sample and its label permissions.");
    }
}

void checkConnectionImport() {
    const auto uri = Database::importConnection("POSTGRESQL://crew:fixture%3Bsecret@db.example/ledger?"
        "sslmode=verify-full&sslrootcert=%2Ftmp%2Fca.pem&channel_binding=prefer");
    const auto keyword = Database::importConnection("host=db.example user=crew dbname='Sales Data' password='part;two' "
        "sslcert='/tmp/client cert.pem'");
    const auto dotnet = Database::importConnection(R"(Host=db.example;Database="Sales Data";User ID=crew;Password="a;""b";SSL Mode=VerifyFull;SSL Certificate=/tmp/client.pem;SSL Key=/tmp/key.pem)");
    const auto parsed = Database::connectionFields(dotnet.address);
    if (uri.password != "fixture;secret" || !Database::urlPassword(uri.address).empty() ||
        uri.address.find("channel_binding=prefer") == std::string::npos || keyword.password != "part;two" ||
        Database::connectionFields(keyword.address).clientCertificate != "/tmp/client cert.pem" ||
        parsed.database != "Sales Data" || parsed.sslMode != "verify-full" || dotnet.password != "a;\"b" ||
        parsed.clientCertificate != "/tmp/client.pem" || parsed.clientKey != "/tmp/key.pem")
        throw std::runtime_error("Connection import lost a field or exposed a password.");
    auto edited = Database::connectionFields(uri.address);
    edited.rootCertificate.clear();
    const auto copied = Database::connectionAddress(edited, uri.address);
    if (copied.find("sslrootcert=") != std::string::npos || copied.find("channel_binding=prefer") == std::string::npos)
        throw std::runtime_error("Clearing a certificate changed an unrelated connection option.");
    for (auto malformed : {R"(host=localhost;password="unterminated)", "host=localhost password=hidden;Pool=true"}) {
        try {
            Database::importConnection(malformed);
            throw std::runtime_error("A malformed connection string was imported.");
        } catch (const std::runtime_error& error) {
            if (std::string_view(error.what()) != "The PostgreSQL connection string is invalid.") throw;
        }
    }
    const auto root = g_getenv("DBCOWBOY_TEST_SSH_CERTIFICATE");
    const auto cert = g_getenv("DBCOWBOY_TEST_TLS_CERT");
    const auto key = g_getenv("DBCOWBOY_TEST_TLS_KEY");
    if (root && cert && key) {
        const auto imported = Database::importConnection(std::string("host=dbcowboy-postgres.test hostaddr=127.0.0.1 user=postgres ") +
            "password=cowboy-fixture sslmode=verify-full sslrootcert='" + root + "' sslcert='" + cert + "' sslkey='" + key + "'");
        const auto result = Database(imported.address, imported.password).query(
            "SELECT client_dn FROM pg_catalog.pg_stat_ssl WHERE pid = pg_catalog.pg_backend_pid()");
        if (result.rows.empty() || result.rows.front().front().find("CN=dbcowboy-fixture-client") == std::string::npos)
            throw std::runtime_error("The imported TLS client certificate was not presented to PostgreSQL.");
    }
}

void checkSshTunnel(const std::string& uri) {
    auto env = [](const char* name) {
        const auto value = g_getenv(name);
        if (!value || !*value) throw std::runtime_error(std::string("Missing SSH fixture setting ") + name);
        return std::string(value);
    };
    SshSettings settings{"127.0.0.1", env("DBCOWBOY_TEST_SSH_USER"), {}, {}, std::stoi(env("DBCOWBOY_TEST_SSH_PORT"))};
    const auto secret = env("DBCOWBOY_TEST_SSH_PASSWORD");
    const auto certificate = env("DBCOWBOY_TEST_SSH_CERTIFICATE");
    const auto fixture = "postgresql:///?host=dbcowboy-postgres.test&hostaddr=127.0.0.1&port=" +
        std::to_string(Database::tunnelTarget(uri).port) + "&user=postgres&dbname=postgres&sslmode=verify-full&sslrootcert=" + certificate;
    const auto credential = Database::urlPassword(uri);
    auto first = Workspace::connectTransport(fixture, settings, secret, "");
    auto verify = [&](const auto& transport) {
        const auto result = Database(transport.address, credential).query(
            "SELECT current_setting('transaction_read_only'), (SELECT ssl FROM pg_stat_ssl WHERE pid=pg_backend_pid())");
        if (result.rows != std::vector<std::vector<std::string>>{{"on", "t"}} ||
            !Database::probeConnection(transport.address, credential, [] { return false; }).ends_with(" · TLS on"))
            throw std::runtime_error("The SSH fixture did not preserve PostgreSQL TLS and the read-only default.");
    };
    verify(first);
    settings.hostKey = first.settings->hostKey;
    first.tunnel.reset();
    if (g_strcmp0(g_getenv("DBCOWBOY_TEST_KEYRING"), "1") == 0) {
        std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free);
        const std::string sshAccount = std::string(id.get()) + ":ssh";
        try {
            ProfilePasswords::write(sshAccount, secret);
            verify(Workspace::connectTransport(fixture, settings, "", id.get()));
            ProfilePasswords::remove(sshAccount);
        } catch (...) {
            try { ProfilePasswords::remove(sshAccount); } catch (...) {}
            throw;
        }
    }
    auto key = settings;
    key.keyFile = env("DBCOWBOY_TEST_SSH_KEY_FILE");
    verify(Workspace::connectTransport(fixture, key, env("DBCOWBOY_TEST_SSH_KEY_PASSPHRASE"), ""));
    auto wrong = settings;
    wrong.hostKey = env("DBCOWBOY_TEST_SSH_WRONG_HOST_KEY");
    try {
        Workspace::connectTransport(fixture, wrong, secret, "");
        throw std::runtime_error("OpenSSH accepted a changed bastion key.");
    } catch (const std::runtime_error& error) {
        if (std::string_view(error.what()).find("HOST IDENTIFICATION HAS CHANGED") == std::string_view::npos) throw;
    }
    auto badName = fixture;
    badName.replace(badName.find("dbcowboy-postgres.test"), std::string_view("dbcowboy-postgres.test").size(), "wrong-postgres.test");
    try {
        verify(Workspace::connectTransport(badName, settings, secret, ""));
        throw std::runtime_error("PostgreSQL accepted a mismatched TLS hostname through SSH.");
    } catch (const std::runtime_error& error) {
        if (std::string_view(error.what()).find("does not match host name") == std::string_view::npos) throw;
    }
}

void checkRowEditor(const std::string& uri) {
    const Relation table{"public", "row_editor_fixture"};
    const auto columns = Database(uri).editableColumns(table, true);
    std::vector<std::string> names;
    for (const auto& column : columns) names.push_back(column.name);
    if (names != std::vector<std::string>{"label", "payload", "keywords", "condition", "reference_table"} ||
        !columns[0].hasDefault || columns[0].nullable || !columns[1].nullable)
        throw std::runtime_error("The row editor did not respect generated columns, defaults, or nullability.");
    const std::string phrase = "Keep 'quotes'\nand newlines";
    Database::apply(uri, "", {
        {table, ChangeKind::insert, {}, {}, std::vector<RowFieldValue>{}},
        {table, ChangeKind::insert, {}, {}, std::vector<RowFieldValue>{{"label", phrase}, {"payload", "null"},
            {"keywords", R"({"north west","quoted value"})"}, {"condition", "on hold"}}}
    });
    const auto inserted = Database(uri).browse(table);
    if (inserted.rows.size() != 2 || inserted.rows[0][1] != "Default label" || !inserted.isNull(0, 2) ||
        inserted.rows[1][1] != phrase || inserted.rows[1][2] != "null" || inserted.isNull(1, 2) ||
        inserted.rows[1][3] != R"({"north west","quoted value"})" || inserted.rows[1][4] != "on hold")
        throw std::runtime_error("Typed insert changed PostgreSQL values, defaults, or SQL NULL.");
    const auto captured = [](const Result& result, size_t row) {
        std::vector<RowFieldValue> fields;
        for (size_t column = 0; column < result.columns.size(); ++column)
            fields.push_back({result.columns[column], result.isNull(row, column) ?
                std::nullopt : std::optional(result.rows[row][column])});
        return fields;
    };
    const auto before = captured(inserted, 1);
    Database::apply(uri, "", {{table, ChangeKind::update, inserted.snapshots[1], {},
        std::vector<RowFieldValue>{{"payload", std::nullopt}}, before}});
    try {
        Database::apply(uri, "", {{table, ChangeKind::update, inserted.snapshots[1], {},
            std::vector<RowFieldValue>{{"label", "Stale"}}, before}});
        throw std::runtime_error("A change from JSON null to SQL NULL was missed.");
    } catch (const std::runtime_error& error) {
        if (std::string(error.what()).find("batch was rolled back") == std::string::npos) throw;
    }
    const auto afterNull = Database(uri).browse(table);
    Database::apply(uri, "", {{table, ChangeKind::update, afterNull.snapshots[1], {},
        std::vector<RowFieldValue>{{"label", ""}}, captured(afterNull, 1)}});
    const auto edited = Database(uri).browse(table);
    if (!edited.rows[1][1].empty() || edited.isNull(1, 1) || !edited.isNull(1, 2) || edited.rows[1][4] != "on hold")
        throw std::runtime_error("Typed update did not distinguish SQL NULL from an empty value.");
    const RowChange firstDelete{table, ChangeKind::remove, inserted.snapshots[0], {}, std::nullopt, captured(inserted, 0)};
    const RowChange staleDelete{table, ChangeKind::remove, inserted.snapshots[1], {}, std::nullopt, before};
    try {
        Database::apply(uri, "", {firstDelete, staleDelete});
        throw std::runtime_error("A stale deletion did not abort the multi-row batch.");
    } catch (const std::runtime_error& error) {
        if (std::string(error.what()).find("batch was rolled back") == std::string::npos) throw;
    }
    if (Database(uri).browse(table).rows != edited.rows)
        throw std::runtime_error("A stale deletion left a partially applied batch.");
    Database::apply(uri, "", {{table, ChangeKind::remove, edited.snapshots[0], {}, std::nullopt, captured(edited, 0)},
                              {table, ChangeKind::remove, edited.snapshots[1], {}, std::nullopt, captured(edited, 1)}});
    const RelationBookmark fixture{"public", "dbcowboy_stage_identity_check"};
    const auto create = "CREATE TABLE public.dbcowboy_stage_identity_check (id integer PRIMARY KEY)";
    const auto drop = "DROP TABLE public.dbcowboy_stage_identity_check";
    Database::writeBatch(uri, "", {create});
    const auto original = Database::catalogueRelation(Database(uri).visibleRelation(fixture).rows.at(0));
    Database::writeBatch(uri, "", {drop, create, "INSERT INTO public.dbcowboy_stage_identity_check VALUES (1)"});
    const auto replacement = Database::catalogueRelation(Database(uri).visibleRelation(fixture).rows.at(0));
    bool refused = false;
    try { Database::apply(uri, "", {{original, ChangeKind::insert, {}, R"({"id":2})"}}); }
    catch (const std::runtime_error& error) {
        if (std::string(error.what()).find("was replaced") == std::string::npos) throw;
        refused = true;
    }
    const auto rows = Database(uri).browse(replacement).rows;
    Database::writeBatch(uri, "", {drop});
    if (original.objectId.empty() || replacement.objectId.empty() || replacement.objectId == original.objectId ||
        !refused || rows != std::vector<std::vector<std::string>>{{"1"}})
        throw std::runtime_error("A stale batch wrote to a replacement relation with the same name.");
}

void checkWrites(const std::string& uri) {
    const auto facts = Database(uri).query(Database::overview, 1);
    if (facts.rows.empty() || facts.rows.front().size() != 6 || facts.rows.front()[3] == "0" ||
        facts.rows.front()[5] == "0" || facts.rows.front()[1].empty())
        throw std::runtime_error("PostgreSQL overview did not describe the fixture database.");
    Relation relation{"public", "shipments"};
    const auto initial = Database(uri).browse(relation);
    auto snapshot = [](const Result& result, const std::string& id) {
        for (size_t i = 0; i < result.rows.size(); ++i)
            if (result.rows[i][0] == id) return result.snapshots.at(i);
        throw std::runtime_error("Missing fixture row " + id + ".");
    };
    RowChange update{relation, ChangeKind::update, snapshot(initial, "101"), R"({"destination":"Test update"})"};
    Database::apply(uri, "", {{relation, ChangeKind::insert, "", R"({"id":999,"destination":"Test"})"}, update});
    try {
        Database::apply(uri, "", {{relation, ChangeKind::insert, "", R"({"id":998,"destination":"Rollback"})"}, update});
        throw std::runtime_error("A stale edit was accepted.");
    } catch (const std::runtime_error& error) {
        if (std::string(error.what()).find("batch was rolled back") == std::string::npos) throw;
    }
    auto updated = Database(uri).browse(relation);
    if (updated.rows.size() != 4 || updated.csv().find("\"999\",\"Test\",\"DEN\"") == std::string::npos ||
            updated.csv().find("\"101\",\"Test update\",\"DEN\"") == std::string::npos ||
            updated.csv().find("\"998\"") != std::string::npos)
        throw std::runtime_error("Staged inserts, updates or rollback did not match the fixture.");
    Database::apply(uri, "", {{relation, ChangeKind::remove, snapshot(updated, "999"), ""},
        {relation, ChangeKind::update, snapshot(updated, "101"), R"({"destination":"Durango"})"}});
}
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--check-cql") {
        try {
            CqlWorkspace::validate("/* fixture */ SELECT * FROM shipments WHERE note = 'a;''b'; -- trailing");
            for (const auto invalid : {"DELETE FROM shipments", "SELECT * FROM shipments; TRUNCATE shipments", "SELECT 'unclosed"}) {
                try { CqlWorkspace::validate(invalid); }
                catch (const std::exception&) { continue; }
                throw std::runtime_error("The CQL read-only guard accepted a prohibited statement.");
            }
            const auto address = std::getenv("DBCOWBOY_TEST_CQL_URI");
            if (address) {
                const CqlWorkspace cql(address);
                const auto catalogue = cql.discover(nullptr);
                const auto& tables = catalogue.tables.rows;
                if ((cql.engine == "Cassandra" && catalogue.cluster.empty()) || catalogue.version.empty() || tables.size() != 2 ||
                    tables[0] != std::vector<std::string>{"shipments", "3600", "864000"} || tables[1][0] != "warehouses")
                    throw std::runtime_error("CQL node metadata, table discovery, default TTL or GC grace failed.");
                if (cql.engine == "ScyllaDB" &&
                    (std::getenv("DBCOWBOY_TEST_SCYLLA_VERSION") ? !catalogue.version.starts_with("6.2") :
                        !catalogue.version.starts_with("Cassandra compatibility ")))
                    throw std::runtime_error("ScyllaDB version visibility was reported incorrectly.");
                const auto schema = cql.columns("shipments", {}, nullptr);
                const auto hasKey = [&](const std::string& name, const std::string& kind) {
                    return std::ranges::any_of(schema.rows.rows, [&](const auto& row) { return row[0] == name && row[1] == kind; });
                };
                if (!hasKey("depot", "partition_key") || !hasKey("sequence", "clustering"))
                    throw std::runtime_error("CQL partition or clustering keys were lost.");
                const auto indexes = cql.indexes("shipments", {}, nullptr);
                const auto unindexed = cql.indexes("warehouses", {}, nullptr);
                if (indexes.rows.columns != std::vector<std::string>{"Index", "Kind", "Target and options"} || indexes.rows.rows.size() != 1 ||
                    indexes.rows.rows[0][0] != "shipment_note_idx" || indexes.rows.rows[0][1].empty() ||
                    indexes.rows.rows[0][2].find("target: note") == std::string::npos ||
                    unindexed.rows.columns != indexes.rows.columns || !unindexed.rows.rows.empty() || !unindexed.next.empty())
                    throw std::runtime_error("CQL index metadata lost the index name, kind, target, or table scope.");
                const auto first = cql.browse("shipments", {}, nullptr);
                const auto last = cql.browse("shipments", first.next, nullptr);
                if (first.rows.rows.size() != 100 || first.next.empty() || last.rows.rows.size() != 5 || !last.next.empty())
                    throw std::runtime_error("CQL paging failed.");
                const auto typed = cql.query("SELECT packet,tags,note,ttl(packet) FROM shipments WHERE depot='western' AND sequence=1", {}, nullptr);
                if (typed.rows.rows.size() != 1 || typed.rows.rows[0][0] != "0xFF0009 · 3 bytes" ||
                    typed.rows.rows[0][1] != "[cold, checked]" || !typed.rows.isNull(0, 2) || std::stoi(typed.rows.rows[0][3]) <= 0)
                    throw std::runtime_error("CQL binary, collection, null or TTL decoding failed.");
                std::cout << cql.engine << " table discovery, key metadata, paging, and typed values passed.\n";
            } else std::cout << "CQL read-only statement guard passed.\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--check-arango") {
        try {
            const auto address = g_getenv("DBCOWBOY_TEST_ARANGO_URI");
            if (!address) throw std::runtime_error("Set DBCOWBOY_TEST_ARANGO_URI to the disposable ArangoDB fixture.");
            auto require = [](bool condition, const char* error) { if (!condition) throw std::runtime_error(error); };
            const ArangoWorkspace arango(address);
            const auto collections = arango.collections(nullptr);
            const auto shipments = std::ranges::find(collections, "shipments", &ArangoWorkspace::Collection::name);
            const auto routes = std::ranges::find(collections, "routes", &ArangoWorkspace::Collection::name);
            const auto depots = std::ranges::find(collections, "depots", &ArangoWorkspace::Collection::name);
            require(collections.size() == 4 && shipments != collections.end() && !shipments->edge &&
                depots != collections.end() && !depots->edge &&
                routes != collections.end() && routes->edge, "ArangoDB collection discovery failed.");
            const auto graphs = arango.graphs(nullptr);
            require(graphs.size() == 1 && graphs[0].name == "registry" && graphs[0].edges.size() == 1 &&
                graphs[0].edges[0].collection == "routes" && graphs[0].edges[0].from == std::vector<std::string>{"shipments"} &&
                graphs[0].edges[0].to == std::vector<std::string>{"warehouses"} &&
                graphs[0].orphanCollections == std::vector<std::string>{"depots"}, "ArangoDB graph metadata failed.");
            const auto orphan = arango.browse(*depots, 0, "", "", nullptr);
            require(orphan.documents.size() == 1 && orphan.documents.front().name == "overflow", "ArangoDB orphan collection browse failed.");
            const auto first = arango.browse(*shipments, 0, "", "", nullptr);
            const auto second = arango.browse(*shipments, 1, "", "", nullptr);
            require(first.more && first.documents.size() == 50 && !second.more && second.documents.size() == 3 &&
                second.documents.front().name == "051", "ArangoDB document paging failed.");
            const auto filtered = arango.browse(*shipments, 0, "state", R"("received")", nullptr);
            require(filtered.documents.size() == 1 && filtered.documents[0].name == "001" &&
                filtered.documents[0].json.find("null") != std::string::npos, "ArangoDB typed document filter failed.");
            const auto edges = arango.browse(*routes, 0, "_key", R"("audit")", nullptr);
            require(edges.documents.size() == 1 && edges.documents[0].name.find("shipments/001 → warehouses/western") != std::string::npos,
                "ArangoDB edge endpoints were lost.");
            const auto& target = edges.documents.front().to;
            require(target && target->identifier == "warehouses/western", "ArangoDB lost the edge link.");
            const auto destination = std::ranges::find(collections, target->collection, &ArangoWorkspace::Collection::name);
            require(destination != collections.end(), "ArangoDB could not find the edge destination collection.");
            const auto followed = arango.browse(*destination, 0, "_id", target->filterValue(), nullptr);
            require(followed.documents.size() == 1 && followed.documents.front().name == "western" && !followed.more,
                "Following the edge did not open the exact destination document.");
            const auto dangling = arango.browse(*routes, 0, "_key", R"("dangling")", nullptr);
            require(dangling.documents.size() == 1 && dangling.documents.front().to &&
                dangling.documents.front().to->collection == destination->name, "ArangoDB lost the missing vertex identifier.");
            const auto unavailable = arango.browse(*destination, 0, "_id", dangling.documents.front().to->filterValue(), nullptr);
            require(unavailable.documents.empty() && !unavailable.more, "A missing vertex matched another document.");
            std::cout << "ArangoDB collection discovery, documents, typed filters and named graphs passed.\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--check-mysql") {
        try {
            const auto address = g_getenv("DBCOWBOY_TEST_MYSQL_URI");
            if (!address) throw std::runtime_error("Set DBCOWBOY_TEST_MYSQL_URI to a disposable MySQL or MariaDB fixture.");
            auto require = [](bool condition, const char* error) { if (!condition) throw std::runtime_error(error); };
            for (const auto invalid : {"SELECT 1; SELECT 2", "SELECT 1 INTO OUTFILE 'disabled'", "SELECT * FROM shipments FOR UPDATE",
                "WITH sample AS (SELECT 1) DELETE FROM shipments", "SELECT 1 /*! INTO @a */", "SELECT 1 /*M! INTO @a */",
                "SELECT /*+ SET_VAR(max_execution_time=100) */ 1", "SELECT GET_LOCK('disabled', 1)", "SELECT @var := 1"}) {
                try { MySqlWorkspace::validate(invalid, ""); }
                catch (const std::invalid_argument&) { continue; }
                throw std::runtime_error("An unsafe MySQL statement was accepted.");
            }
            MySqlWorkspace::validate("WITH selected AS (SELECT 1) SELECT * FROM selected; # comment", "");
            const MySqlWorkspace mysql(address);
            const auto catalog = mysql.discover(nullptr);
            const std::string expected = std::string_view(address).starts_with("mariadb:") ? "MariaDB" : "MySQL";
            const bool checkHistory = g_strcmp0(g_getenv("DBCOWBOY_TEST_MARIADB_HISTORY"), "1") == 0;
            require(catalog.engine == expected && catalog.relations.size() == (checkHistory ? 6 : 4), "MySQL or MariaDB discovery failed.");
            const auto relation = std::ranges::find(catalog.relations, "shipments", &MySqlWorkspace::Relation::name);
            require(relation != catalog.relations.end(), "MySQL or MariaDB did not find the fixture table.");
            require(!relation->hasVersionHistory(), "A regular table was marked as system-versioned.");
            if (checkHistory) {
                const auto explicitTable = std::ranges::find(catalog.relations, "temporal\x60orders", &MySqlWorkspace::Relation::name);
                const auto implicitTable = std::ranges::find(catalog.relations, "temporal_implicit", &MySqlWorkspace::Relation::name);
                require(explicitTable != catalog.relations.end() && explicitTable->hasVersionHistory() &&
                    implicitTable != catalog.relations.end() && implicitTable->hasVersionHistory(), "MariaDB versioned table discovery failed.");
                const auto snapshot = mysql.versionHistory(*explicitTable, nullptr);
                const auto& history = snapshot.preview;
                const auto implicitHistory = mysql.versionHistory(*implicitTable, nullptr).preview;
                const auto current = mysql.browse(*explicitTable, 0, nullptr);
                std::set<std::string> descriptions;
                for (const auto& row : history.rows) descriptions.insert(row[1]);
                require(history.columns == std::vector<std::string>{"id", "note", "payload", "optional_note",
                        "row_number_in_preview", "Valid from", "Valid until"} &&
                    history.rows.size() == 3 && history.rows[0][1] == "After update" &&
                    descriptions == std::set<std::string>{"After update", "Before update", "Deleted row"} &&
                    implicitHistory.rows.size() == 2 && implicitHistory.rows[0][1] == "Current value" &&
                    implicitHistory.rows[1][1] == "Initial value" && current.rows.size() == 1 && current.rows[0][1] == "After update",
                    "MariaDB lost versions, period columns or history order.");
                require(snapshot.pairs.size() == 1 && history.rows[snapshot.pairs[0].older][1] == "Before update",
                    "MariaDB did not pair the matching row versions.");
                const auto changes = MySqlWorkspace::History::difference(history, snapshot.pairs[0]);
                require(changes.rows.size() == 3 && changes.rows[0][1] == "Before update" && changes.rows[0][2] == "After update" &&
                    changes.rows[1][3] == "Changed beyond this preview" &&
                    changes.isNull(2, 1) && !changes.isNull(2, 2) && changes.rows[2][2] == "NULL",
                    "MariaDB did not preserve long-value changes or SQL NULL.");
                if (const auto limitedAddress = g_getenv("DBCOWBOY_TEST_MARIADB_HISTORY_LIMITED_URI")) {
                    const MySqlWorkspace limited(limitedAddress);
                    const auto visible = limited.discover(nullptr);
                    const auto table = std::ranges::find(visible.relations, "limited_history", &MySqlWorkspace::Relation::name);
                    require(table != visible.relations.end(), "The restricted versioned table was missing.");
                    bool denied = false;
                    try { limited.versionHistory(*table, nullptr); }
                    catch (const std::runtime_error& error) {
                        if (std::string_view(error.what()).find("cannot verify the system-period columns") == std::string_view::npos)
                            throw;
                        denied = true;
                    }
                    require(denied, "Ordinary columns were exposed as validity periods.");
                }
            }
            const auto indexes = mysql.indexes(*relation, nullptr);
            const auto field = [&](const char* name) {
                const auto found = std::ranges::find(indexes.columns, name);
                require(found != indexes.columns.end(), "Expected index metadata column is missing.");
                return static_cast<size_t>(found - indexes.columns.begin());
            };
            const auto name = field("Key_name"), sequence = field("Seq_in_index"), column = field("Column_name"), length = field("Sub_part");
            std::vector<std::pair<std::string, std::string>> prefix;
            for (const auto& row : indexes.rows) if (row[name] == "shipment_prefix")
                prefix.emplace_back(row[sequence], row[column] + (row[sequence] == "1" ? ":" + row[length] : ""));
            std::ranges::sort(prefix);
            require(prefix == std::vector<std::pair<std::string, std::string>>{{"1", "note:12"}, {"2", "id"}},
                "MySQL index term order or prefix length was lost.");
            if (expected == "MariaDB") {
                const auto ignored = field("Ignored");
                require(std::ranges::any_of(indexes.rows, [&](const auto& row) {
                    return row[name] == "shipment_prefix" && row[ignored] == "YES";
                }), "MariaDB ignored index metadata was lost.");
            } else {
                const auto visible = field("Visible"), expression = field("Expression");
                require(std::ranges::any_of(indexes.rows, [&](const auto& row) {
                    return row[name] == "shipment_lower" && row[visible] == "NO" && row[expression].find("lower") != std::string::npos;
                }), "MySQL invisible functional index metadata was lost.");
            }
            const auto notes = std::ranges::find(catalog.relations, "lane`notes", &MySqlWorkspace::Relation::name);
            require(notes != catalog.relations.end() && mysql.foreignKeys(*notes, nullptr).rows == std::vector<std::vector<std::string>>{
                {"lane_lookup", "1", "zone", "cowboy_fixture", "lanes", "zone", "CASCADE", "RESTRICT"},
                {"lane_lookup", "2", "code", "cowboy_fixture", "lanes", "code", "CASCADE", "RESTRICT"}},
                "Foreign-key metadata lost table scope, key order, or referential actions.");
            const auto structure = mysql.structure(*relation, nullptr);
            const auto first = mysql.browse(*relation, 0, nullptr), second = mysql.browse(*relation, 1, nullptr);
            require(structure.rows.size() == 4 && structure.rows[3][5].find("GENERATED") != std::string::npos,
                "MySQL generated column metadata failed.");
            require(first.rows.size() == 100 && first.truncated && first.isNull(0, 1) &&
                first.rows[0][2] == "X'FF0009' · 3 bytes" && !second.truncated && second.rows.size() == 21 && second.rows[0][0] == "101",
                "MySQL or MariaDB paging and typed values failed.");
            const auto result = mysql.query("WITH sample AS (SELECT id,note FROM outbound WHERE id=2) SELECT id AS value,note AS value FROM sample",
                false, nullptr);
            const auto plan = mysql.query("SELECT * FROM shipments WHERE id=9", true, nullptr);
            require(result.rows.size() == 1 && result.rows[0][1] == "Shipment 2" && result.columns[0] == result.columns[1] &&
                plan.rows.size() == 1 && plan.rows[0][0].find("query_block") != std::string::npos,
                "MySQL read-only SQL or JSON plans failed.");
            const auto requireDigestError = [&](std::string_view expectedError) {
                try { mysql.statementDigests(nullptr); }
                catch (const std::runtime_error& error) {
                    if (std::string_view(error.what()).find(expectedError) != std::string_view::npos) return;
                    throw;
                }
                throw std::runtime_error("An unavailable Performance Schema returned statement digests.");
            };
            if (const auto digestAddress = g_getenv("DBCOWBOY_TEST_MYSQL_DIGEST_URI")) {
                const auto digests = MySqlWorkspace(digestAddress).statementDigests(nullptr);
                require(digests.columns == std::vector<std::string>{"Normalized statement", "Calls", "Total ms", "Average ms",
                        "Rows examined", "Errors", "Last seen"} &&
                    std::ranges::any_of(digests.rows, [](const auto& row) {
                        return row[0].find("shipments") != std::string::npos && row[0].find("note") != std::string::npos &&
                            row[0].find('?') != std::string::npos && row[0].find("42") == std::string::npos && std::stoull(row[1]) > 0;
                    }) && std::ranges::none_of(digests.rows, [](const auto& row) {
                        return row[0].find("outside_digest_probe") != std::string::npos;
                    }), "Statement digests lost normalization, timing metadata, or schema isolation.");
                requireDigestError("cannot read statement digests");
            } else if (g_strcmp0(g_getenv("DBCOWBOY_TEST_MYSQL_DIGEST_DISABLED"), "1") == 0) {
                requireDigestError("Performance Schema is disabled");
            }
            std::cout << expected << " schema browsing, paging, generated columns, read-only SQL and query plans passed.\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--check-sqlite") {
        try {
            const auto file = g_getenv("DBCOWBOY_TEST_SQLITE_FILE");
            if (!file) throw std::runtime_error("Set DBCOWBOY_TEST_SQLITE_FILE to the disposable SQLite fixture.");
            const SqliteWorkspace sqlite(file);
            auto require = [](bool value, const char* error) { if (!value) throw std::runtime_error(error); };
            require(sqlite.protectsExportDestination(file) && sqlite.protectsExportDestination(std::string(file) + "-wal") &&
                !sqlite.protectsExportDestination(std::string(file) + ".csv"),
                "SQLite export destination protection rejected the wrong file.");
            if (const auto alias = g_getenv("DBCOWBOY_TEST_SQLITE_FILE_ALIAS"))
                require(sqlite.protectsExportDestination(alias), "SQLite export destination protection missed a hard link.");
            const std::unique_ptr<char, decltype(&g_free)> isolated(g_dir_make_tmp("dbcowboy-sqlite-XXXXXX", nullptr), g_free);
            require(isolated != nullptr, "Could not create a temporary SQLite replacement fixture.");
            struct ReplacementFixture {
                std::filesystem::path directory, selected, original;
                ~ReplacementFixture() {
                    std::error_code error;
                    std::filesystem::remove(selected, error);
                    std::filesystem::remove(original, error);
                    std::filesystem::remove(directory, error);
                }
            } paths{isolated.get(), std::filesystem::path(isolated.get()) / "selected.db",
                    std::filesystem::path(isolated.get()) / "original.db"};
            std::filesystem::copy_file(file, paths.selected);
            const SqliteWorkspace opened(paths.selected);
            std::filesystem::create_hard_link(paths.selected, paths.original);
            std::filesystem::remove(paths.selected);
            std::filesystem::copy_file(paths.original, paths.selected);
            try {
                (void)opened.discover(nullptr);
                throw std::logic_error("The SQLite workspace followed a replacement file without reopening.");
            } catch (const std::runtime_error& error) {
                if (std::string_view(error.what()).find("Reopen it to continue.") == std::string_view::npos) throw;
            }
            const SqliteWorkspace replacement(paths.selected);
            require(opened.protectsExportDestination(paths.original) &&
                !replacement.protectsExportDestination(paths.original) && replacement.discover(nullptr).relations.size() == 4,
                "SQLite export protection or explicit reopen lost the selected file identity.");
            const auto overview = sqlite.discover(nullptr);
            require(overview.relations.size() == 4 && overview.bytes > 0, "SQLite file metadata or schema discovery failed.");
            const auto healthy = sqlite.checkIntegrity(nullptr);
            require(!healthy.truncated && healthy.rows == std::vector<std::vector<std::string>>{{"ok"}},
                "SQLite did not report a healthy file.");
            if (const auto path = g_getenv("DBCOWBOY_TEST_SQLITE_FAULTY_FILE")) {
                const auto faulty = SqliteWorkspace(path).checkIntegrity(nullptr);
                require(faulty.truncated && faulty.rows.size() == 20 && std::ranges::all_of(faulty.rows, [](const auto& row) {
                    return row.front().find("NULL value in ") != std::string::npos;
                }), "SQLite integrity errors were hidden or unbounded.");
            }
            const auto table = std::ranges::find(overview.relations, "ship\"ments", &SqliteWorkspace::Relation::name);
            require(table != overview.relations.end(), "SQLite did not find the quoted table.");
            const auto columns = sqlite.structure(*table, nullptr);
            require(columns.rows.size() == 4 && columns.rows.back().back() == "Stored generated", "SQLite generated column metadata failed.");
            const auto indexes = sqlite.indexes(*table, nullptr);
            require(!indexes.truncated && indexes.rows.size() == 2 && indexes.rows.front() ==
                std::vector<std::string>{"shipment\"sort", "1", "(expression)", "DESC", "NOCASE", "Yes", "Explicit", "Yes"} &&
                indexes.rows.back()[2] == "id", "SQLite index terms, partial flag, or collation failed.");
            const auto lanes = std::ranges::find(overview.relations, "shipping lanes", &SqliteWorkspace::Relation::name);
            const auto notes = std::ranges::find(overview.relations, "lane notes", &SqliteWorkspace::Relation::name);
            require(lanes != overview.relations.end() && notes != overview.relations.end(), "SQLite foreign-key fixture tables are missing.");
            const auto primary = sqlite.indexes(*lanes, nullptr);
            require(primary.rows.size() == 2 && std::ranges::all_of(primary.rows, [](const auto& row) { return row[6] == "Primary key"; }),
                "SQLite WITHOUT ROWID primary key metadata failed.");
            const auto keys = sqlite.foreignKeys(*notes, nullptr);
            std::vector<std::string> explicitColumns, implicitColumns;
            for (const auto& key : keys.rows) {
                if (key[6] == "RESTRICT") explicitColumns.push_back(key[1] + ":" + key[2] + ":" + key[4] + ":" + key[5]);
                if (key[6] == "SET NULL") implicitColumns.push_back(key[4]);
            }
            require(keys.rows.size() == 4 && explicitColumns == std::vector<std::string>{"1:zone:zone:CASCADE", "2:code:code:CASCADE"} &&
                implicitColumns == std::vector<std::string>{"(parent primary key)", "(parent primary key)"},
                "SQLite foreign-key metadata lost composite or implicit column mappings.");
            const auto first = sqlite.browse(*table, 0, nullptr), second = sqlite.browse(*table, 1, nullptr);
            require(first.rows.size() == 100 && first.truncated && second.rows.size() == 21 && !second.truncated &&
                second.rows[0][0] == "101" && first.isNull(0, 1) && first.rows[0][2] == "X'FF0009' · 3 bytes",
                "SQLite typed previews or paging failed.");
            auto read = sqlite.query("SELECT id AS value,note AS value FROM outbound WHERE id = 2; -- one statement", false, nullptr);
            require(read.rows.size() == 1 && read.rows[0][1] == "Shipment 2" && read.columns[0] == read.columns[1],
                "SQLite read query failed.");
            require(sqlite.query("SELECT * FROM outbound WHERE id = 9", true, nullptr).rows.size() == 1, "SQLite query plan failed.");
            for (const auto text : {"DELETE FROM \"ship\"\"ments\"", "ATTACH ':memory:' AS other", "SELECT load_extension('disabled')",
                "PRAGMA query_only=OFF", "PRAGMA main.integrity_check", "SELECT 1; SELECT 2"}) {
                try { sqlite.query(text, false, nullptr); }
                catch (const std::invalid_argument&) { continue; }
                throw std::runtime_error("SQLite accepted a blocked statement.");
            }
            std::cout << "SQLite file discovery, metadata, typed previews, paging, query plans and read-only checks passed.\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--check-redis") {
        try {
            const auto address = g_getenv("DBCOWBOY_TEST_REDIS_URI");
            if (!address) throw std::runtime_error("Set DBCOWBOY_TEST_REDIS_URI to the disposable Redis fixture.");
            auto require = [](bool condition, const char* error) { if (!condition) throw std::runtime_error(error); };
            RedisWorkspace redis(address);
            require(redis.identity().ends_with(" · DB 3") && redis.databaseName() == "db3",
                "Redis endpoint identity did not use the selected database.");
            for (auto variable : {"DBCOWBOY_TEST_REDIS_CLUSTER_URI", "DBCOWBOY_TEST_REDIS_SENTINEL_URI"}) {
                if (const auto endpoint = g_getenv(variable)) {
                    bool rejected = false;
                    try { RedisWorkspace(endpoint).scan("*", "0", nullptr, true); }
                    catch (const std::invalid_argument& error) {
                        rejected = std::string_view(error.what()) == "Choose a standalone Redis endpoint for key browsing.";
                    }
                    require(rejected, "Redis accepted an unsupported topology or failed after starting the key scan.");
                }
            }
            for (const auto& [milliseconds, expected] : std::initializer_list<std::pair<int64_t, std::string_view>>{
                {-2, "Key unavailable"}, {-1, "No expiration"}, {0, "Less than 1 s"}, {999, "Less than 1 s"},
                {1000, "1 s"}, {61999, "1 m 1 s"}, {8040123, "2 h 14 m"}, {93600000, "1 d 2 h"}})
                require(RedisWorkspace::describeExpiration(milliseconds) == expected, "Redis expiration formatting failed.");
            const auto grouped = RedisWorkspace::groupKeys({"shipment:101", std::string{static_cast<char>(255), ':', '1'},
                "0xFF:1", "shipment:west:102", "standalone", ":leading", ""});
            require(grouped.size() == 4 && grouped[0].label == "shipment:*" && grouped[0].indexes == std::vector<size_t>{0, 3} &&
                grouped[1].label == "0xFF:*" && grouped[1].indexes == std::vector<size_t>{1} &&
                grouped[2].label == "0xFF:*" && grouped[2].indexes == std::vector<size_t>{2} &&
                grouped[3].label == "Other keys" && grouped[3].indexes == std::vector<size_t>{4, 5, 6},
                "Redis key grouping changed key identity or namespace order.");
            require(RedisWorkspace::hashCommandPreview(std::string{'"', '\\', '\0', static_cast<char>(255)}, "", "42") ==
                R"(HSCAN "\"\\\x00\xFF" 42 MATCH "*" COUNT 100)" &&
                RedisWorkspace::hashCommandPreview(std::string(129, '\0'), "state:*", "0").find("\"… 0 MATCH \"state:*\"") != std::string::npos,
                "Hash command preview lost binary identity, cursor, filter, or truncation.");
            const auto longKey = std::string(300, 'x');
            const auto textKey = RedisWorkspace::clipboardKey(longKey + "é");
            const auto binaryKey = RedisWorkspace::clipboardKey(longKey + std::string{'\0', static_cast<char>(255)});
            const auto emptyKey = RedisWorkspace::clipboardKey({});
            const auto controlKey = RedisWorkspace::clipboardKey("a\nb");
            require(textKey.text == longKey + "é" && !textKey.escaped && binaryKey.text == "\"" + longKey + "\\x00\\xFF\"" &&
                binaryKey.escaped && emptyKey.text == R"("")" && emptyKey.escaped && controlKey.text == R"("a\x0Ab")" && controlKey.escaped,
                "Redis clipboard formatting did not preserve the complete key.");
            for (auto invalid : {"http://localhost", "redis://localhost/-1", "redis://localhost//", "redis://localhost?tls=false",
                "redis://localhost:0", "redis://cowboy@localhost"}) {
                try { RedisWorkspace parsed(invalid); }
                catch (const std::invalid_argument&) { continue; }
                throw std::runtime_error("Redis accepted an invalid endpoint.");
            }
            std::set<std::string> keys;
            std::string cursor = "0";
            unsigned scans = 0;
            do {
                const auto page = redis.scan("scan:*", cursor, nullptr, scans == 0);
                keys.insert(page.keys.begin(), page.keys.end());
                cursor = page.cursor;
            } while (++scans < 100 && cursor != "0");
            require(scans > 1 && cursor == "0" && keys.size() == 280 &&
                std::ranges::all_of(keys, [](const auto& key) { return key.starts_with("scan:"); }),
                "Redis key scan or cursor handling failed.");
            const auto visits = redis.inspect("shipment:2048", "*", "0", nullptr);
            require(visits.type == "hash" && visits.count == 4 && visits.ttl > 0 &&
                std::ranges::any_of(visits.entries, [](const auto& field) {
                    return field.name == "binary" && field.value == "0xFF0009";
                }), "Redis hash inspection did not retain field types or TTL.");
            const auto filtered = redis.inspect("shipment:2048", "dest*", "0", nullptr);
            require(filtered.entries.size() == 1 && filtered.entries.front().value == "Salt Lake City", "Redis hash filter failed.");
            const std::string_view exactBinaryKey("shipment:bin\0key", 16);
            const auto binary = redis.inspect(exactBinaryKey, "*", "0", nullptr);
            const auto copied = RedisWorkspace::clipboardKey(exactBinaryKey);
            require(binary.entries.size() == 1 && binary.entries.front().value == "54 pending" &&
                copied.text == R"("shipment:bin\x00key")" && copied.escaped, "Redis binary key lookup or clipboard formatting failed.");
            for (const auto& [key, type, item] : {std::tuple{"summary", "string", "54 pending"}, {"stops", "list", "Boise"},
                {"tags", "set", "cold"}, {"priority", "zset", "2"}, {"events", "stream", "state = received"}}) {
                const auto inspected = redis.inspect("shipment:" + std::string(key), "*", "0", nullptr);
                require(inspected.type == type && inspected.ttl == -1 &&
                    std::ranges::any_of(inspected.entries, [&](const auto& entry) { return entry.value == item; }),
                    "Redis data type preview failed.");
            }
            require(redis.inspect("unrelated", "*", "0", nullptr).type == "none", "Redis read a key from the wrong logical database.");
            for (const auto& [type, middle, end] : {std::tuple{"list", "101", "205"},
                {"zset", "cargo-101", "cargo-205"}, {"stream", "1-101", "1-205"}}) {
                const auto key = "page:" + std::string(type);
                const auto first = redis.inspect(key, "*", "0", nullptr);
                require(first.type == type && first.count == 205 && first.entries.size() == 100 &&
                    first.cursor.starts_with(std::string(type) + ':') && first.limited == (first.type == "stream") &&
                    first.entries.front().value.find("omitted") == std::string::npos, "Redis first range page failed.");
                const auto next = redis.inspect(key, "*", first.cursor, nullptr);
                require(next.entries.size() == 100 && next.entries.front().name == middle && !next.limited, "Redis second range page failed.");
                const auto last = redis.inspect(key, "*", next.cursor, nullptr);
                require(last.entries.size() == 5 && last.entries.back().name == end && last.cursor == "0", "Redis last range page failed.");
                const auto reset = redis.inspect(key, "*", first.type == "list" ? "zset:100" : "list:100", nullptr);
                require(!reset.entries.empty() && reset.entries.front().name == first.entries.front().name,
                    "A Redis continuation for a different data type must restart at the first page.");
            }
            std::cout << "Redis endpoint, bounded SCAN, field filtering, binary preview, TTL and data type checks passed.\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--check-mongo") {
        try {
            auto address = g_getenv("DBCOWBOY_TEST_MONGO_URI");
            if (!address) throw std::runtime_error("Set DBCOWBOY_TEST_MONGO_URI to the disposable MongoDB fixture.");
            MongoWorkspace mongo(address, "cowboy_mongo_fixture");
            const auto sources = mongo.refreshCollections();
            const auto shipment = std::ranges::find(sources, "shipments", &MongoWorkspace::Source::name);
            const auto view = std::ranges::find(sources, "shipment_summary", &MongoWorkspace::Source::name);
            if (shipment == sources.end() || shipment->view || view == sources.end() || !view->view)
                throw std::runtime_error("MongoDB discovery did not distinguish collections and views.");
            const std::string credentials = "cowboy_reader:cowboy-mongo-fixture@";
            std::string scoped(address);
            const auto account = scoped.find(credentials);
            if (account == std::string::npos) throw std::runtime_error("Set the MongoDB fixture reader URI.");
            scoped.replace(account, credentials.size(), "cowboy_view_only:cowboy-view-fixture@");
            MongoWorkspace viewReader(scoped, "cowboy_mongo_fixture");
            const auto visible = viewReader.refreshCollections();
            const auto summarized = viewReader.read("shipment_summary", "{}", false);
            if (visible.size() != 1 || !visible.front().view || visible.front().name != "shipment_summary" ||
                summarized.documents.size() != 1 || summarized.documents.front().json.find("received") == std::string::npos)
                throw std::runtime_error("The find-only fixture role could not discover or browse its MongoDB view.");
            const auto indexes = mongo.indexes("shipments");
            const auto compound = std::ranges::find(indexes.documents, "shipment_state_reference", &MongoWorkspace::Document::title);
            if (indexes.limited || indexes.documents.size() != 2 || compound == indexes.documents.end())
                throw std::runtime_error("MongoDB did not return the fixture indexes.");
            const auto definition = MongoWorkspace::inspect(compound->json);
            const auto keys = std::ranges::find(definition, "key", &MongoWorkspace::ViewField::name);
            const auto hidden = std::ranges::find(definition, "hidden", &MongoWorkspace::ViewField::name);
            const auto partial = std::ranges::find(definition, "partialFilterExpression", &MongoWorkspace::ViewField::name);
            if (keys == definition.end() || keys->children.size() != 2 || keys->children[0].name != "state" ||
                keys->children[1].name != "reference" || keys->children[1].value.find("-1") == std::string::npos ||
                hidden == definition.end() || hidden->value != "true" || partial == definition.end() ||
                partial->children.empty() || partial->children.front().name != "reference")
                throw std::runtime_error("MongoDB did not preserve index key order, direction or options.");
            const auto validation = mongo.validation("shipments");
            if (validation.limited || validation.documents.size() != 1 || !mongo.validation("archive").documents.empty())
                throw std::runtime_error("MongoDB did not distinguish configured validation from unrelated settings.");
            const auto settings = MongoWorkspace::inspect(validation.documents.front().json);
            const auto rule = std::ranges::find(settings, "validator", &MongoWorkspace::ViewField::name);
            const auto level = std::ranges::find(settings, "validationLevel", &MongoWorkspace::ViewField::name);
            const auto action = std::ranges::find(settings, "validationAction", &MongoWorkspace::ViewField::name);
            if (settings.size() != 3 || rule == settings.end() || rule->children.size() != 1 ||
                rule->children.front().name != "$jsonSchema" || level == settings.end() || level->value != R"("moderate")" ||
                action == settings.end() || action->value != R"("warn")")
                throw std::runtime_error("MongoDB did not preserve schema rules and enforcement settings.");
            using Order = MongoWorkspace::DocumentOrder;
            std::unique_ptr<GCancellable, decltype(&g_object_unref)> cancelled(g_cancellable_new(), g_object_unref);
            g_cancellable_cancel(cancelled.get());
            try {
                (void)mongo.read("archive", R"({"eligible":true})", false, {}, Order::ascending, 0, cancelled.get());
                throw std::logic_error("A cancelled MongoDB read returned documents.");
            } catch (const std::runtime_error& error) {
                if (std::string_view(error.what()) != "MongoDB operation stopped.") throw;
            }
            const auto ascending = mongo.read("archive", R"({"eligible":true})", false, {}, Order::ascending);
            const auto descending = mongo.read("archive", R"({"eligible":true})", false, {}, Order::descending);
            if (!ascending.limited || ascending.documents.size() != 50 || ascending.documents.front().title != R"("001")" ||
                ascending.documents.back().title != R"("050")" || !descending.limited || descending.documents.size() != 50 ||
                descending.documents.front().title != R"("051")" || descending.documents.back().title != R"("002")")
                throw std::runtime_error("MongoDB should filter and sort on the server before taking the document preview.");
            const auto ascendingTail = mongo.read("archive", R"({"eligible":true})", false, {}, Order::ascending, ascending.documents.size());
            const auto descendingTail = mongo.read("archive", R"({"eligible":true})", false, {}, Order::descending, descending.documents.size());
            if (ascendingTail.limited || ascendingTail.documents.size() != 1 || ascendingTail.documents.front().title != R"("051")" ||
                descendingTail.limited || descendingTail.documents.size() != 1 || descendingTail.documents.front().title != R"("001")")
                throw std::runtime_error("Sorted MongoDB pages lost the last matching document.");
            int32_t byteOffset = 0;
            for (int expected = 1; expected <= 3; ++expected) {
                const auto page = mongo.read("archive", R"({"preview_bytes":true})", false, {}, Order::ascending, byteOffset);
                if (page.documents.size() != 1 || page.documents.front().title != "\"byte-" + std::to_string(expected) + "\"" ||
                    page.limited != (expected < 3))
                    throw std::runtime_error("MongoDB paging must advance by the number of documents displayed when the byte budget is reached.");
                byteOffset += static_cast<int32_t>(page.documents.size());
            }
            const auto found = mongo.read("shipments", R"({"_id":{"$oid":"64f000000000000000000001"}})", false);
            if (found.documents.size() != 1 || found.limited)
                throw std::runtime_error("MongoDB did not return the requested ObjectId.");
            auto fields = MongoWorkspace::inspect(found.documents.front().json);
            auto has = [&](std::string_view name, std::string_view type) {
                return std::ranges::any_of(fields, [&](const auto& field) { return field.name == name && field.type == type; });
            };
            if (!has("_id", "ObjectId") || !has("cost", "Decimal128") || !has("received", "Date") || !has("details", "Document"))
                throw std::runtime_error("MongoDB lost BSON types in the inspector.");
            const auto groups = mongo.read("shipments", R"([{"$group":{"_id":"$state","count":{"$sum":1}}},{"$sort":{"_id":1}}])", true);
            if (groups.documents.size() != 2 || groups.documents[0].json.find("51") == std::string::npos)
                throw std::runtime_error("MongoDB aggregation returned unexpected groups.");
            constexpr auto pipeline = R"([{"$match":{"state":"received"}},{"$project":{"details":0}}])";
            const auto initial = mongo.read("shipments", pipeline, true, MongoWorkspace::StagePreview{1, false});
            const auto input = mongo.read("shipments", pipeline, true, MongoWorkspace::StagePreview{2, false});
            const auto output = mongo.read("shipments", pipeline, true, MongoWorkspace::StagePreview{2, true});
            if (!initial.limited || initial.documents.size() != 50 || input.documents.size() != 1 || output.documents.size() != 1 ||
                input.documents.front().json.find("\"details\"") == std::string::npos ||
                output.documents.front().json.find("\"details\"") != std::string::npos)
                throw std::runtime_error("MongoDB stage previews returned the wrong input, output, or window size.");
            const auto preview = mongo.read("shipments", "{}", false);
            if (!preview.limited || preview.documents.size() != 50)
                throw std::runtime_error("MongoDB preview did not honor its document limit.");
            auto rejects = [&](const char* text, bool aggregate, std::optional<MongoWorkspace::StagePreview> stage = {}) {
                try { mongo.read("shipments", text, aggregate, stage); }
                catch (const std::invalid_argument&) { return; }
                throw std::runtime_error("MongoDB accepted an unsupported write or JavaScript query.");
            };
            rejects(R"({"$where":"return true"})", false);
            rejects(R"([{"$out":"target"}])", true);
            rejects(R"([{"$facet":{"nested":[{"$merge":"target"}]}}])", true);
            rejects(R"([{"$match":{}},{"$out":"target"}])", true, MongoWorkspace::StagePreview{1, true});
            rejects(R"([{"$match":{}}])", true, MongoWorkspace::StagePreview{2, false});
            std::cout << "MongoDB discovery, BSON inspection, filtering, aggregation, indexes and validation passed.\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (argc == 2 && std::string(argv[1]) == "--check") {
        try {
            checkWorkspace();
            const std::vector<WorkspaceCommand> commands{
                {"New query", "Query", {}},
                {"Browse Orders", "Table · warehouse", {}},
                {"Favorite Weekly Ångström", "Query tab", {}},
                {"Connect Staging", "Saved connection", {}}
            };
            if (CommandPalette::search("warehouse ord", commands) != std::vector<size_t>{1} ||
                CommandPalette::search("ång favorite", commands) != std::vector<size_t>{2} ||
                CommandPalette::search("saved staging", commands) != std::vector<size_t>{3} ||
                !CommandPalette::search("missing", commands).empty() ||
                CommandPalette::search("  ", std::vector<WorkspaceCommand>(75, commands.front())).size() != 40)
                throw std::runtime_error("Command search lost multi-term matching, Unicode case folding, or the result limit.");
            ResultChart::check();
            SQLLanguage::check();
            VectorLens::check();
            auto uri = g_getenv("DBCOWBOY_TEST_URL");
            if (!uri) throw std::runtime_error("Set DBCOWBOY_TEST_URL to the disposable fixture URL.");
            Database probe(uri);
            auto marker = probe.query("SELECT marker FROM public.dbcowboy_ci_fixture");
            if (marker.rows != std::vector<std::vector<std::string>>{{"71d11840-fd52-460a-871b-e4134b17c232"}})
                throw std::runtime_error("Write checks require the bundled disposable PostgreSQL fixture.");
            const auto copied = probe.query("SELECT '雪' AS label, NULL::text AS label, 'NULL' AS label_2");
            Result clipboardFixture;
            clipboardFixture.columns = {"id", "note"};
            clipboardFixture.rows = {{"1", "snow\t\"雪\""}, {"2", "ignored"}, {"3", "a\nb"}};
            clipboardFixture.nullColumns = {{}, {false, true}, {}};
            if (clipboardFixture.clipboardTable({2, 1, 0}) != "id\tnote\r\n3\t\"a\nb\"\r\n2\tNULL\r\n1\t\"snow\t\"\"雪\"\"\"")
                throw std::runtime_error("The row clipboard table lost display order, SQL NULL, or escaped text.");
            std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
            const auto verifyJSON = [&](const std::string& json, bool array) {
                if (!json_parser_load_from_data(parser.get(), json.data(), json.size(), nullptr)) return false;
                auto root = json_parser_get_root(parser.get());
                if (array) {
                    if (!JSON_NODE_HOLDS_ARRAY(root) || json_array_get_length(json_node_get_array(root)) != 1) return false;
                    root = json_array_get_element(json_node_get_array(root), 0);
                }
                if (!JSON_NODE_HOLDS_OBJECT(root)) return false;
                auto row = json_node_get_object(root);
                auto null = json_object_get_member(row, "label_3");
                return g_strcmp0(json_object_get_string_member(row, "label"), "雪") == 0 &&
                    g_strcmp0(json_object_get_string_member(row, "label_2"), "NULL") == 0 && null && JSON_NODE_HOLDS_NULL(null);
            };
            if (!verifyJSON(copied.json(0), false) || !verifyJSON(copied.json(), true))
                throw std::runtime_error("JSON results lost a duplicate alias, SQL NULL, or literal NULL text.");
            if (decodeSQLFile(std::string_view("\xFF\xFE\x53\x00\x0A\x00", 6)) != "S\n")
                throw std::runtime_error("Opening SQL did not preserve UTF-16 file text.");
            auto suggestions = Database(uri).completions("dest");
            if (suggestions.rows.empty() || suggestions.rows.front().front() != "public.shipments.destination")
                throw std::runtime_error("PostgreSQL completion catalogue omitted a visible column.");
            const auto hasCompletion = [&](const std::string& prefix, const std::string& qualifier,
                                           const std::vector<std::string>& expected) {
                const auto rows = Database(uri).completions(prefix, qualifier).rows;
                return std::ranges::find(rows, expected) != rows.end();
            };
            if (!hasCompletion("ship", "public", {"public.shipments", "shipments", "Relation"}) ||
                !hasCompletion("dest", "shipments", {"public.shipments.destination", "destination", "Column"}) ||
                !hasCompletion("dest", "shipment_alias", {"public.shipments.destination", "destination", "Column"}))
                throw std::runtime_error("Qualified SQL completion did not preserve schema, table, and alias prefixes.");
            if (Database(uri).query(SQLLanguage::format("select 'a'\n'b' as value")).rows !=
                    std::vector<std::vector<std::string>>{{"ab"}})
                throw std::runtime_error("Formatting changed the meaning of the SQL fixture.");
            auto batch = Database(uri).readBatch({"SELECT generate_series(1, 2003)", "SELECT 7"});
            SQLCancellation diagnosticCancellation;
            try {
                Database(uri).readBatch({"SELECT 1", "SELECT '雪🙂', missing_fixture_column"}, &diagnosticCancellation);
                throw std::runtime_error("An invalid SQL batch unexpectedly succeeded.");
            } catch (const PostgresStatementError& error) {
                if (error.statement != 1 || error.position != 14)
                    throw std::runtime_error("PostgreSQL's Unicode error position did not identify the failing statement.");
            }
            SQLCancellation previewCancellation;
            const auto preview = Database(uri).readBatch({"SELECT generate_series(1, 2003)"}, &previewCancellation, true);
            if (preview.size() != 1 || !preview[0].truncated || preview[0].rows.size() != 2'000)
                throw std::runtime_error("Cancellable single-statement execution lost the result preview limit.");
            if (batch.size() != 2 || !batch[0].truncated || batch[0].rows.size() != 2'000 ||
                    batch[1].rows != std::vector<std::vector<std::string>>{{"7"}})
                throw std::runtime_error("Read-only statement batch lost a result set.");
            try {
                Database(uri).readBatch({"SET TRANSACTION READ WRITE", "SELECT 7"});
                throw std::runtime_error("A statement batch changed the read-only transaction.");
            } catch (const std::runtime_error& error) {
                if (std::string(error.what()).find("Remaining statements were not run") == std::string::npos) throw;
            }
            const std::string writeFixture = "public.dbcowboy_sql_write_check";
            const auto createFixture = "CREATE TABLE " + writeFixture + "(id integer PRIMARY KEY)";
            try {
                Database::writeBatch(uri, "", {createFixture, "SELECT 1 / 0"});
                throw std::runtime_error("A failed SQL write batch unexpectedly committed.");
            } catch (const std::runtime_error& error) {
                if (std::string(error.what()).find("division by zero") == std::string::npos) throw;
            }
            if (Database(uri).query("SELECT to_regclass('" + writeFixture + "') IS NULL").rows !=
                std::vector<std::vector<std::string>>{{"t"}})
                throw std::runtime_error("A failed SQL write batch left its table behind.");
            const auto wrote = Database::writeBatch(uri, "", {createFixture,
                "INSERT INTO " + writeFixture + " SELECT generate_series(1, 2003) RETURNING id"});
            if (wrote.size() != 2 || !wrote[1].committed || wrote[1].affected != 2003 || !wrote[1].truncated || wrote[1].rows.size() != 2'000 ||
                Database(uri).query("SELECT count(*) FROM " + writeFixture).rows != std::vector<std::vector<std::string>>{{"2003"}})
                throw std::runtime_error("Write results or committed rows did not match the SQL fixture.");
            Database::writeBatch(uri, "", {"DROP TABLE " + writeFixture});
            const auto ruleBatch = Database::writeBatch(uri, "", SQLLanguage::statements(
                "CREATE TEMP TABLE editor_rule_probe (value integer) ON COMMIT DROP; "
                "CREATE RULE probe AS ON INSERT TO editor_rule_probe DO INSTEAD "
                "(NOTIFY editor_rule_probe; NOTIFY editor_rule_probe_alt); SELECT 7;"));
            if (ruleBatch.size() != 3 || ruleBatch.back().rows != std::vector<std::vector<std::string>>{{"7"}})
                throw std::runtime_error("A rule with multiple actions did not run as a single SQL statement.");
            SQLCancellation cancellation;
            auto interrupted = std::async(std::launch::async, [&] {
                try {
                    Database::writeBatch(uri, "", {createFixture, "SELECT pg_catalog.pg_sleep(8)"}, &cancellation);
                } catch (const std::runtime_error& error) {
                    return std::string_view(error.what()).find("SQL run cancelled") != std::string_view::npos;
                }
                return false;
            });
            const auto waitUntilActive = [&](const SQLCancellation& token, const std::string& statement = "pg_sleep",
                                             const std::string& wait = "") {
                Database observer(uri);
                for (int attempt = 0; attempt < 100; ++attempt) {
                    const auto found = observer.query(R"sql(
                    SELECT FROM pg_catalog.pg_stat_activity
                    WHERE state = 'active' AND pg_catalog.starts_with(query, $1)
                      AND pg_catalog.strpos(query, $2) > 0 AND ($3 = '' OR wait_event_type = $3)
                    )sql", 1, {token.prefix, statement, wait});
                    if (!found.rows.empty()) return true;
                    std::this_thread::sleep_for(std::chrono::milliseconds(25));
                    observer.query("SELECT pg_catalog.pg_stat_clear_snapshot()");
                }
                return false;
            };
            if (!waitUntilActive(cancellation) || !cancellation.request() || !Database::cancel(cancellation, uri, "") ||
                interrupted.wait_for(std::chrono::seconds(3)) != std::future_status::ready || !interrupted.get() ||
                Database(uri).query("SELECT pg_catalog.to_regclass('" + writeFixture + "') IS NULL").rows !=
                    std::vector<std::vector<std::string>>{{"t"}})
                throw std::runtime_error("SQL cancellation did not interrupt the active statement and roll back its preceding write.");
            SQLCancellation readCancellation(SQLCancellation::Kind::read);
            auto reading = std::async(std::launch::async, [&] {
                try {
                    Database(uri).cancellableOperation(readCancellation, [](Database& db) {
                        return db.query("SELECT pg_catalog.pg_sleep(8)");
                    });
                } catch (const std::runtime_error& error) {
                    return std::string_view(error.what()) == "PostgreSQL read cancelled.";
                }
                return false;
            });
            if (!waitUntilActive(readCancellation) || !readCancellation.request() || !Database::cancel(readCancellation, uri, "") ||
                reading.wait_for(std::chrono::seconds(3)) != std::future_status::ready || !reading.get())
                throw std::runtime_error("PostgreSQL read cancellation did not interrupt the active statement.");
            const std::string lockedFixture = "public.dbcowboy_sql_write_lock_check";
            Database::writeBatch(uri, "", {createFixture, "CREATE TABLE " + lockedFixture + " (LIKE " + writeFixture + ")"});
            const std::vector<RowChange> staged{
                {{"public", "dbcowboy_sql_write_check"}, ChangeKind::insert, "", R"({"id":1})"},
                {{"public", "dbcowboy_sql_write_lock_check"}, ChangeKind::insert, "", R"({"id":2})"}
            };
            SQLCancellation holder;
            auto holding = std::async(std::launch::async, [&] {
                try { Database::writeBatch(uri, "", {"LOCK TABLE " + lockedFixture + " IN ACCESS EXCLUSIVE MODE", "SELECT pg_catalog.pg_sleep(8)"}, &holder); }
                catch (const std::runtime_error&) {}
            });
            if (!waitUntilActive(holder)) throw std::runtime_error("Could not acquire the staged-write fixture lock.");
            SQLCancellation stagedCancel(SQLCancellation::Kind::stagedChanges);
            auto applying = std::async(std::launch::async, [&] {
                try { Database::apply(uri, "", staged, &stagedCancel); }
                catch (const std::runtime_error& error) {
                    return std::string_view(error.what()).starts_with("Staged changes cancelled.");
                }
                return false;
            });
            if (!waitUntilActive(stagedCancel, "dbcowboy_sql_write_lock_check", "Lock") || !stagedCancel.request() ||
                !Database::cancel(stagedCancel, uri, "") || applying.wait_for(std::chrono::seconds(3)) != std::future_status::ready ||
                !applying.get() || Database(uri).query("SELECT count(*) FROM " + writeFixture).rows != std::vector<std::vector<std::string>>{{"0"}})
                throw std::runtime_error("Cancelling a lock wait did not roll back the staged batch.");
            if (!holder.request() || !Database::cancel(holder, uri, "") || holding.wait_for(std::chrono::seconds(3)) != std::future_status::ready)
                throw std::runtime_error("Could not release the staged-write fixture lock.");
            holding.get();
            SQLCancellation retry(SQLCancellation::Kind::stagedChanges);
            bool sealed = false;
            Database::apply(uri, "", staged, &retry, [&] { sealed = !retry.request(); });
            if (!sealed || Database(uri).query("SELECT count(*) FROM " + writeFixture).rows != std::vector<std::vector<std::string>>{{"1"}} ||
                Database(uri).query("SELECT count(*) FROM " + lockedFixture).rows != std::vector<std::vector<std::string>>{{"1"}})
                throw std::runtime_error("The retried staged batch was not sealed before commit or did not persist both changes.");
            Database::writeBatch(uri, "", {"DROP TABLE " + writeFixture, "DROP TABLE " + lockedFixture});
            const auto install = Database::extensionPlan(ExtensionAction::install, "hstore", Database(uri).extensionInventory());
            if (!install) throw std::runtime_error("The extension cancellation fixture requires hstore to be available and uninstalled.");
            Database::writeBatch(uri, "", {R"sql(
                CREATE FUNCTION public.dbcowboy_pause_extension_check() RETURNS event_trigger LANGUAGE plpgsql
                AS $$ BEGIN PERFORM pg_catalog.pg_sleep(8); END; $$
            )sql", "CREATE EVENT TRIGGER dbcowboy_pause_extension_check ON ddl_command_end WHEN TAG IN ('CREATE EXTENSION') "
                    "EXECUTE FUNCTION public.dbcowboy_pause_extension_check()"});
            SQLCancellation extensionCancel(SQLCancellation::Kind::extensionChange);
            auto installing = std::async(std::launch::async, [&] {
                try { Database::applyExtension(uri, "", *install, &extensionCancel); }
                catch (const std::runtime_error& error) {
                    return std::string_view(error.what()).starts_with("Extension change cancelled.");
                }
                return false;
            });
            if (!waitUntilActive(extensionCancel, "CREATE EXTENSION", "Timeout") || !extensionCancel.request() ||
                !Database::cancel(extensionCancel, uri, "") || installing.wait_for(std::chrono::seconds(3)) != std::future_status::ready ||
                !installing.get() || Database(uri).query("SELECT count(*) FROM pg_catalog.pg_extension WHERE extname = 'hstore'").rows !=
                    std::vector<std::vector<std::string>>{{"0"}})
                throw std::runtime_error("Cancelling extension installation did not roll back its PostgreSQL objects.");
            Database::writeBatch(uri, "", {"DROP EVENT TRIGGER dbcowboy_pause_extension_check",
                                             "DROP FUNCTION public.dbcowboy_pause_extension_check()"});
            auto profilePassword = g_getenv("DBCOWBOY_TEST_PROFILE_PASSWORD");
            const auto originalAddress = "postgresql://crew:fixture-secret@db.old.example/ledger?hostaddr=127.0.0.1&sslmode=verify-full&sslrootcert=%2Ftmp%2Ffixture.pem";
            auto fields = Database::connectionFields(originalAddress);
            const auto unchanged = Database::connectionAddress(fields, originalAddress);
            fields.host = "db.new.example";
            fields.database = "team & notes";
            fields.user = "crew+new";
            const auto changed = Database::connectionAddress(fields, originalAddress);
            const auto edited = Database::connectionFields(changed);
            const auto remote = Database::connectionAddress({"db.remote.example"}, {});
            const auto local = Database::connectionAddress({}, {});
            const auto report = Database::probeConnection(uri, "", [] { return false; });
            if (unchanged != Database::savedAddress(originalAddress) ||
                edited.host != fields.host || edited.database != fields.database || edited.user != fields.user ||
                changed.find("sslrootcert=%2Ftmp%2Ffixture.pem") == std::string::npos ||
                changed.find("hostaddr=") != std::string::npos || !Database::urlPassword(changed).empty() ||
                Database::connectionFields(remote).sslMode != "verify-full" ||
                Database::connectionFields(local).sslMode != "disable" || !report.starts_with("Connected as ") ||
                report.find(" · PostgreSQL ") == std::string::npos || !report.ends_with(" · TLS off"))
                throw std::runtime_error("Connection editor lost TLS settings, URI escaping, or connection test details.");
            fields.port = "66000";
            try {
                Database::connectionAddress(fields, originalAddress);
                throw std::runtime_error("Connection editor accepted an invalid port.");
            } catch (const std::runtime_error& error) {
                if (std::string_view(error.what()).find("1 to 65535") == std::string::npos) throw;
            }
            checkConnectionImport();
            checkRestrictedDiscovery(uri);
            if (g_strcmp0(g_getenv("DBCOWBOY_TEST_KEYRING"), "1") == 0) {
                if (!profilePassword || !*profilePassword) throw std::runtime_error("The keyring fixture needs the database password.");
                checkProfilePasswords(uri, profilePassword);
            }
            if (g_getenv("DBCOWBOY_TEST_SSH_PORT")) checkSshTunnel(uri);
            Database(Database::savedAddress(uri), profilePassword ? profilePassword : "").query("SELECT 1");
            auto result = probe.query("SELECT current_setting('transaction_read_only')");
            if (result.rows != std::vector<std::vector<std::string>>{{"on"}}) return 1;
            auto table = Database(uri).browse({"public", "shipments"});
            if (table.rows.size() != 3) return 1;
            const Relation checkpoints{"public", "route_checkpoints"};
            const auto firstPage = Database(uri).browse(checkpoints);
            const auto secondPage = Database(uri).browse(checkpoints, 1);
            if (!firstPage.truncated || firstPage.rows.size() != 250 || firstPage.snapshots.size() != 250 ||
                firstPage.rows.front() != std::vector<std::string>{"1", "1"} ||
                firstPage.rows.back() != std::vector<std::string>{"50", "3"} ||
                secondPage.truncated || secondPage.rows.size() != 50 || secondPage.snapshots.size() != 50 ||
                secondPage.rows.front() != std::vector<std::string>{"51", "3"} ||
                secondPage.rows.back() != std::vector<std::string>{"100", "3"})
                throw std::runtime_error("Table pages did not preserve composite primary-key order and row snapshots.");
            const auto gridResult = probe.query(
                "SELECT * FROM (VALUES ('10', 'NULL'), ('2', NULL), ('3', 'Ångström'), ('2.00', 'Depot')) AS x(id, note)");
            ResultGridOptions grid;
            grid.sort = ResultGridOptions::Sort{0, false};
            if (grid.visibleRows(gridResult) != std::vector<size_t>{1, 3, 2, 0})
                throw std::runtime_error("Result sorting did not preserve numeric ordering and tied row identity.");
            const auto decimals = probe.query(R"SQL(
                SELECT * FROM (VALUES ('10'), ('1x'), ('2'), ('1000000000000000000000000000000000000000002'),
                    ('1000000000000000000000000000000000000000001'), ('-1e99999'), ('.0001'), ('+1.0000e-4'),
                    ('-0'), (NULL), ('1e100000'), ('-0.0001'), ('-0.0001000000000000000000000000000000000001'),
                    ('1e-100000')) AS sample(value)
                )SQL");
            const auto numericAscending = grid.visibleRows(decimals);
            grid.sort->descending = true;
            if (numericAscending != std::vector<size_t>{9, 5, 12, 11, 8, 13, 6, 7, 2, 0, 4, 3, 10, 1} ||
                grid.visibleRows(decimals) != std::vector<size_t>{1, 10, 3, 4, 0, 2, 6, 7, 13, 8, 11, 12, 5, 9})
                throw std::runtime_error("Result grid lost exact decimal order, type grouping, or stable numeric ties.");
            grid.sort->descending = false;
            grid.filters[1] = "@NULL";
            auto nullRows = ResultGridOptions::select(gridResult, grid.visibleRows(gridResult));
            grid.filters[1] = "=NULL";
            auto literalRows = ResultGridOptions::select(gridResult, grid.visibleRows(gridResult));
            grid = {};
            grid.search = "ång";
            if (nullRows.rows != std::vector<std::vector<std::string>>{{"2", "NULL"}} || !nullRows.isNull(0, 1) ||
                literalRows.rows != std::vector<std::vector<std::string>>{{"10", "NULL"}} || literalRows.isNull(0, 1) ||
                grid.visibleRows(gridResult) != std::vector<size_t>{2} ||
                ResultGridOptions::select(secondPage, {49, 0}).snapshots !=
                    std::vector<std::string>{secondPage.snapshots[49], secondPage.snapshots[0]})
                throw std::runtime_error("Result filtering lost SQL NULL, Unicode search, or row snapshot identity.");
            auto keys = Database(uri).inspect({"public", "shipments"}, RelationSection::foreignKeys);
            auto related = Database(uri).inspect({"public", "depots"}, RelationSection::relationships);
            auto indexes = Database(uri).inspect({"public", "shipments"}, RelationSection::indexes);
            auto overview = Database(uri).inspect({"public", "shipment_archive"}, RelationSection::overview);
            auto large = Database(uri).query(Database::largestTables);
            auto idle = Database(uri).query(Database::idleIndexes);
            if (std::none_of(large.rows.begin(), large.rows.end(), [](const auto& row) { return row[1] == "shipments"; }) ||
                std::none_of(idle.rows.begin(), idle.rows.end(), [](const auto& row) { return row[2] == "shipment_destination_idx"; }) ||
                std::any_of(idle.rows.begin(), idle.rows.end(), [](const auto& row) { return row[2] == "shipments_pkey"; }))
                throw std::runtime_error("Database activity omitted readable storage or misclassified a constraint index.");
            auto catalog = Database(uri).extensionInventory();
            auto plan = Database(uri).readBatch({
                "EXPLAIN (VERBOSE, FORMAT JSON) SELECT s.id, g.n FROM public.shipments s CROSS JOIN generate_series(1,2) g(n)"});
            const PostgresPlan outline(plan.at(0).rows.at(0).at(0));
            if (outline.roots.size() != 1 || outline.roots[0].children.size() != 2 ||
                outline.roots[0].rows.empty() || outline.roots[0].detail.find("\"Plans\"") != std::string::npos ||
                !PostgresPlan("[{\"Plan\":{\"Node Type\":\"Broken\",\"Plans\":null}}]").roots.empty())
                throw std::runtime_error("PostgreSQL EXPLAIN outline lost the plan hierarchy or accepted malformed children.");
            auto vectors = Database(uri).query(Database::vectorColumns, 200, {"false"});
            Database(uri).query(Database::sessions);
            const auto assignmentRows = probe.visibleRelation({"public", "route_assignments"}).rows;
            const auto graphFocus = Database::catalogueRelation(assignmentRows.at(0));
            const RelationBookmark previous{"routes.archive", "route.zone", RelationSection::columns};
            const auto limited = Database(uri).query(Database::catalogue, 1);
            const auto previousRows = probe.visibleRelation(previous).rows;
            if (std::ranges::any_of(limited.rows, [&](const auto& row) {
                return row[0] == previous.schema && row[1] == previous.name;
            }) || previousRows.size() != 1 || previousRows[0][0] != previous.schema ||
                previousRows[0][1] != previous.name || previousRows[0][4].empty() ||
                !probe.visibleRelation({previous.schema, "missing.route.zone"}).rows.empty())
                throw std::runtime_error("Saved table lookup lost a qualified identifier beyond the catalogue preview.");
            const auto previousRelation = Database::catalogueRelation(previousRows.front());
            const auto graph = Database::decodeRelationshipGraph(probe.relationshipGraph(graphFocus, false));
            const auto schemaGraph = Database::decodeRelationshipGraph(probe.relationshipGraph(graphFocus, true));
            if (graph.truncated || graph.links.size() != 3 ||
                std::none_of(graph.links.begin(), graph.links.end(), [&](const auto& link) {
                    return link.source == graphFocus && link.target == graphFocus;
                }) ||
                std::none_of(graph.links.begin(), graph.links.end(), [&](const auto& link) {
                    return link.source.name == "route_audit" && !link.source.keyed && link.target == graphFocus;
                }) ||
                std::none_of(graph.links.begin(), graph.links.end(), [&](const auto& link) {
                    return link.name == "route_zone_fk" && link.source == graphFocus &&
                        link.target == previousRelation &&
                        link.sourceColumns == "\"Zone A\", zone_b" && link.targetColumns == "a, b";
                }) ||
                std::none_of(schemaGraph.links.begin(), schemaGraph.links.end(), [](const auto& link) {
                    return link.name == "shipment_depot";
                }))
                throw std::runtime_error("Foreign key graph lost relation identity, direction or column order.");
            const auto assignment = Database(uri).browse(graphFocus);
            const auto keyDrafts = probe.referenceDrafts(graphFocus, assignment.rowTextValues(0));
            const auto cellDrafts = probe.referenceDrafts(graphFocus, assignment.rowTextValues(0), "Zone A");
            const auto unrelatedCell = probe.referenceDrafts(graphFocus, assignment.rowTextValues(0), "id");
            if (keyDrafts.rows.size() != 2 || keyDrafts.rows.front()[0] != "previous_assignment_fk" ||
                !keyDrafts.isNull(0, 2) || keyDrafts.rows.back()[2].find("a = '2' AND b = '7'") == std::string::npos ||
                cellDrafts.rows != std::vector<std::vector<std::string>>{keyDrafts.rows.back()} || !unrelatedCell.rows.empty() ||
                Database(uri).query(keyDrafts.rows.back()[2]).rows != std::vector<std::vector<std::string>>{{"2", "7"}})
                throw std::runtime_error("Foreign-key drafts changed composite column order or included a NULL key.");
            auto staleAssignment = graphFocus;
            staleAssignment.objectId = previousRelation.objectId;
            if (staleAssignment.objectId == graphFocus.objectId ||
                !probe.referenceDrafts(staleAssignment, assignment.rowTextValues(0)).rows.empty())
                throw std::runtime_error("A foreign-key lookup reused a row from a different table object.");
            const Relation labels{"public", "route_labels"};
            const auto labelData = Database(uri).browse(labels);
            const auto lookupDrafts = probe.referenceDrafts(labels, labelData.rowTextValues(0));
            const auto missingDrafts = probe.referenceDrafts(labels, labelData.rowTextValues(1));
            if (lookupDrafts.rows.size() != 1 || missingDrafts.rows.size() != 1 || !missingDrafts.isNull(0, 2) ||
                Database(uri).query(lookupDrafts.rows[0][2]).rows != std::vector<std::vector<std::string>>{{labelData.rows[0][1]}})
                throw std::runtime_error("Foreign-key lookup did not preserve escaped array key text.");
            if (keys.rows.size() != 1 || keys.rows[0][0] != "shipment_depot" || keys.rows != related.rows ||
                    indexes.rows.empty() || indexes.columns.at(3) != "scans" || indexes.columns.at(8) != "valid" ||
                    overview.rows.size() != 1 || overview.rows[0][3] != "2" || overview.rows[0][4] != "2" ||
                    std::none_of(catalog.begin(), catalog.end(), [](const auto& extension) { return extension.name == "plpgsql"; }) ||
                    outline.roots.empty() ||
                    vectors.columns.size() != 9 || vectors.columns.back() != "hnsw_available" ||
                    table.csv().find("\"101\",\"Durango\",\"DEN\"\r\n") == std::string::npos)
                return 1;
            checkWrites(uri);
            checkRowEditor(uri);
            Database::checkExtensionManagement(uri);
            if (g_strcmp0(g_getenv("DBCOWBOY_TEST_INSIGHTS"), "1") == 0) {
                const auto similarity = Database(uri).extensionInsight("pg_trgm", 0, "PostgreSQL", "PostgreSQL");
                const auto settings = Database(uri).extensionSettings("pg_stat_statements");
                if (!std::ranges::any_of(settings.rows, [](const auto& row) { return row[0] == "pg_stat_statements.track"; }))
                    throw std::runtime_error("The extension settings did not expose the preloaded extension parameter.");
                const auto stats = Database(uri).extensionInsight("pg_stat_statements", 0);
                const auto cache = Database(uri).extensionInsight("pg_buffercache", 1);
                const auto relations = Database(uri).extensionInsight("pg_buffercache", 0);
                const auto servers = Database(uri).extensionInsight("postgres_fdw", 0);
                const auto tables = Database(uri).extensionInsight("postgres_fdw", 1);
                const auto statementBars = ExtensionInsight::page("pg_stat_statements")->sections.front().chart->bars(stats.rows);
                const auto cacheBars = ExtensionInsight::page("pg_buffercache")->sections.front().chart->bars(relations.rows);
                if (similarity.rows.empty() || similarity.rows[0][0] != "1" ||
                    similarity.rows[0][4].find("pos") == std::string::npos || std::stoi(similarity.rows[0][6]) <= 0 ||
                    stats.rows.empty() || stats.columns.back() != "cache_hit_percent" || cache.rows.empty() ||
                    std::stoi(cache.rows.front().front()) <= 0 || relations.rows.empty() ||
                    statementBars.empty() || !statementBars.front().display.ends_with(" ms") ||
                    cacheBars.empty() || cacheBars.front().display != relations.rows.front()[5] ||
                    std::none_of(servers.rows.begin(), servers.rows.end(), [](const auto& row) {
                        return row[0] == "cowboy_fixture_remote" && row[1].find("host=unused.example") != std::string::npos && row[2] == "1";
                    }) || std::none_of(tables.rows.begin(), tables.rows.end(), [](const auto& row) {
                        return row[1] == "cowboy_fixture_foreign";
                    }) || (servers.csv() + tables.csv()).find("fixture-mapping-secret") != std::string::npos)
                    throw std::runtime_error("The extension workbench did not return the expected fixture data.");
            }
            if (g_strcmp0(g_getenv("DBCOWBOY_TEST_SPATIAL"), "1") == 0) {
                const auto layers = Database(uri).extensionInsight("postgis", 0);
                const auto findLayer = [&](const std::string& column) {
                    return std::find_if(layers.rows.begin(), layers.rows.end(), [&](const auto& row) {
                        return row[1] == "cowboy_fixture_spatial" && row[2] == column;
                    });
                };
                const auto planar = findLayer("planar"), geodesic = findLayer("geodesic");
                if (planar == layers.rows.end() || geodesic == layers.rows.end() ||
                    Database(uri).spatialSample(*planar).rows != std::vector<std::vector<std::string>>{{"2", "2"}} ||
                    Database(uri).spatialSample(*geodesic).rows != std::vector<std::vector<std::string>>{{"10", "20"}})
                    throw std::runtime_error("PostGIS did not return both expected sample centroids.");
            }
            if (g_strcmp0(g_getenv("DBCOWBOY_TEST_SCHEDULED"), "1") == 0) {
                const auto jobs = Database(uri).extensionInsight("pg_cron", 0);
                const auto runs = Database(uri).extensionInsight("pg_cron", 1);
                const auto partitions = Database(uri).extensionInsight("pg_partman", 0);
                const auto graphs = Database(uri).extensionInsight("age", 0);
                if (std::none_of(jobs.rows.begin(), jobs.rows.end(), [](const auto& row) {
                    return row[1] == "cowboy fixture" && row[5] == "f";
                }) || std::none_of(runs.rows.begin(), runs.rows.end(), [](const auto& row) {
                    return row[2] == "failed" && row[7] == "fixture failure";
                }) || std::none_of(partitions.rows.begin(), partitions.rows.end(), [](const auto& row) {
                    return row[0] == "public.cowboy_fixture_partitioned" && std::stoi(row[5]) > 0;
                }) || std::find(graphs.rows.begin(), graphs.rows.end(), std::vector<std::string>{"cowboy_fixture_graph", "Depot", "ROUTES_TO"}) == graphs.rows.end())
                    throw std::runtime_error("Scheduled jobs, partitions, or graph fixture rows were missing.");
            }
            if (const auto timescale = g_getenv("DBCOWBOY_TEST_TIMESCALE_URL")) {
                const auto hypertables = Database(timescale).extensionInsight("timescaledb", 0);
                const auto jobs = Database(timescale).extensionInsight("timescaledb", 1);
                if (std::none_of(hypertables.rows.begin(), hypertables.rows.end(), [](const auto& row) {
                    return row[1] == "cowboy_fixture_hypertable" && row[2] == "1";
                }) || std::none_of(jobs.rows.begin(), jobs.rows.end(), [](const auto& row) {
                    return row[1] == "cowboy_fixture_job" && row[4] == "f";
                })) throw std::runtime_error("TimescaleDB did not report the fixture hypertable and paused job.");
            }
            if (const auto citus = g_getenv("DBCOWBOY_TEST_CITUS_URL")) {
                const auto nodes = Database(citus).extensionInsight("citus", 0);
                const auto tables = Database(citus).extensionInsight("citus", 1);
                if (std::none_of(nodes.rows.begin(), nodes.rows.end(), [](const auto& row) { return row[2] == "coordinator"; }) ||
                    std::none_of(tables.rows.begin(), tables.rows.end(), [](const auto& row) {
                        return row[0].ends_with("cowboy_fixture_citus") && row[1] == "local";
                    })) throw std::runtime_error("Citus did not report the fixture coordinator and managed table.");
            }
            if (const auto pgmq = g_getenv("DBCOWBOY_TEST_QUEUE_URL")) {
                const auto queues = Database(pgmq).extensionInsight("pgmq", 0);
                if (std::none_of(queues.rows.begin(), queues.rows.end(), [](const auto& row) {
                    return row[0] == "cowboy_fixture_queue" && row[1] == "2" && row[4] == "1" && row[5] == "1";
                })) throw std::runtime_error("PGMQ did not report the fixture queue’s visible and in-flight messages.");
            }
            if (g_strcmp0(g_getenv("DBCOWBOY_TEST_VECTOR"), "1") == 0) {
                const auto columns = Database(uri).vectorInventory();
                const auto footprint = Database(uri).extensionFootprint("vector");
                const auto settings = Database(uri).extensionSettings("vector");
                for (const std::string_view name : {"hnsw.ef_search", "ivfflat.probes"})
                    if (!std::ranges::any_of(settings.rows, [name](const auto& row) {
                        return row[0] == name && std::stoi(row[1]) > 0;
                    }))
                        throw std::runtime_error("The vector tuning defaults were absent from the diagnostic session.");
                if (!std::ranges::any_of(footprint.counts.rows, [](const auto& row) {
                        return row[0] == "Types" && std::stoi(row[1]) > 0;
                    }) || !std::ranges::any_of(footprint.columns.rows, [](const auto& row) {
                        return row[0] == "public.dbcowboy_extension_array" && row[1] == "embeddings" && row[2].ends_with("[]");
                    }) || !std::ranges::any_of(footprint.indexes.rows, [](const auto& row) {
                        return row[1] == "dbcowboy_vector_ann_cosine" && row[2] == "hnsw" && std::stoll(row[4]) > 0 &&
                            row[5] == "cowboy_vector.vector_cosine_ops" && row[6] == "Default" && row[7] == "Valid" &&
                            std::stoll(row[8]) >= 0;
                    }))
                    throw std::runtime_error("The extension footprint lost object counts, array columns, or index dependencies.");
                const auto fixtureColumn = [&](const std::string& storage) {
                    return std::find_if(columns.begin(), columns.end(), [&](const auto& column) {
                        return column.table == "dbcowboy_vector_lab" && column.storage == storage &&
                            column.typeSchema == "cowboy_vector";
                    });
                };
                const auto full = fixtureColumn("vector");
                const auto half = fixtureColumn("halfvec");
                if (full == columns.end() || half == columns.end())
                    throw std::runtime_error("Vector fixture columns were omitted from the inventory.");
                const auto view = std::ranges::find(columns, "dbcowboy_vector_readonly", &VectorColumnInfo::table);
                if (!half->canDraftIndex() || view == columns.end() || view->canDraftIndex())
                    throw std::runtime_error("Vector index drafting was not gated by relation kind and HNSW availability.");
                const auto draftColumns = Database(uri).vectorInventory(true);
                const auto sparse = std::ranges::find(draftColumns, "dbcowboy_sparse_vector_draft", &VectorColumnInfo::table);
                if (sparse == draftColumns.end() || !sparse->canDraftIndex() || sparse->canExplore() ||
                    sparse->dimensions != "5000" || !std::ranges::all_of(columns, &VectorColumnInfo::canExplore))
                    throw std::runtime_error("Sparse vector drafting was absent or exposed to dense exploration.");
                Database::checkVectorDrafts(uri, *half, *sparse);
                const auto sample = Database(uri).vectorInspect(*full, "", "");
                const auto colors = VectorColorGroups(sample.rows.rows);
                const auto grouping = colors.fields.find("row:model_revision");
                if (grouping == colors.fields.end() || grouping->second.values != std::vector<std::optional<std::string>>{"r1", std::nullopt} ||
                    grouping->second.rowGroups != std::vector<size_t>{0, 0, 1, 0, 0} ||
                    colors.metadata[0].at("row:label").displayText() != "Anchor" ||
                    colors.metadata[2].at("row:model_revision").displayText() != "SQL NULL")
                    throw std::runtime_error("Vector metadata lost a readable value or its real SQL NULL.");
                const auto health = Database(uri).vectorHealth(*full, "");
                if (health.totals.rows != 6 || health.totals.missing() != 1 || health.zeroCount != 1 ||
                    health.sampleCount != 5 || health.norms != std::pair(0.0, 1.0) ||
                    health.dimensions != std::map<size_t, size_t>{{2, 1}, {3, 4}} || health.spaces.size() != 2 ||
                    health.spaces.front().counts.rows != 5 || health.spaces.front().counts.missing() != 1)
                    throw std::runtime_error("Vector column health omitted totals, missing groups, zero vectors, norms, or dimensions.");
                if (sample.coverage.rows != std::vector<std::vector<std::string>>{{"6", "5", "1"}} ||
                    sample.scopes.rows.size() != 2 || sample.rows.rows.empty() || sample.rows.rows.front()[0] != "Anchor")
                    throw std::runtime_error("Vector fixture coverage or scope is incorrect.");
                const auto& anchor = sample.rows.rows.front();
                const auto cosine = Database(uri).vectorNeighbors(*full, anchor[2], "", anchor[1], VectorMetric::cosine);
                const auto pasted = Database(uri).vectorNeighbors(*full, anchor[2], "", "  [ 1, 0, 0 ]  ", VectorMetric::cosine);
                const auto l2 = Database(uri).vectorNeighbors(*half, anchor[2], "near", anchor[1], VectorMetric::l2);
                if (cosine.rows.size() != 2 || cosine.rows[0][0] != "Anchor" || cosine.rows[1][0] != "Near" ||
                    cosine.rows != pasted.rows || l2.rows.size() != 1 || l2.rows[0][0] != "Near")
                    throw std::runtime_error("Vector fixture neighbors crossed dimensions or embedding spaces.");
                const auto ranked = Database::vectorNeighborSample(cosine);
                const auto rankedLens = VectorLens(ranked.rows, 0);
                const auto rankedMetadata = VectorColorGroups(ranked.rows);
                if (ranked.columns.back() != "distance" || ranked.rows.front()[1] != anchor[1] ||
                    ranked.rows.front()[6] != "0" || rankedLens.points.size() != 2 ||
                    !rankedMetadata.metadata.front().contains("row:label"))
                    throw std::runtime_error("Ranked neighbor previews lost their projection, metadata, or original distance.");
                VectorInvestigation rankedView;
                rankedView.scope = anchor[2];
                rankedView.filter = "Other model";
                rankedView.metric = 1;
                rankedView.focus = VectorBookmark{sample.primaryKey, ranked.rows[1][3]};
                rankedView.pin = VectorBookmark{sample.primaryKey, anchor[3]};
                rankedView.rankedSearch = VectorRankedSearch{VectorBookmark{sample.primaryKey, anchor[3]}, anchor[2], "", 0};
                const auto restoredRanked = Database(uri).vectorInspect(*full, rankedView.scope, rankedView.filter, &rankedView);
                if (!restoredRanked.ranked || restoredRanked.rows.rows != ranked.rows ||
                    restoredRanked.restoredFocus != ranked.rows[1][3] || restoredRanked.restoredPin != anchor[3])
                    throw std::runtime_error("Saved ranked investigation changed the original search, focus, or pin.");
                rankedView.rankedSearch->seed.key = "[999999]";
                const auto expiredRanked = Database(uri).vectorInspect(*full, rankedView.scope, "Anchor", &rankedView);
                if (expiredRanked.ranked || expiredRanked.notice.find("saved search seed is unavailable") == std::string::npos)
                    throw std::runtime_error("An unavailable ranked seed did not fall back safely.");
                const auto fallback = Database(uri).vectorSearchQuality(*full, anchor, "", VectorMetric::cosine);
                if (fallback.planned.approximate || fallback.exact.rows.size() != 2 || fallback.shared != 2)
                    throw std::runtime_error("The vector experiment mislabeled an exact-only plan.");
                auto stale = anchor;
                stale[3] = "[99999]";
                try {
                    Database(uri).vectorSearchQuality(*full, stale, "", VectorMetric::cosine);
                    throw std::runtime_error("The vector experiment accepted a stale anchor.");
                } catch (const std::runtime_error& error) {
                    if (std::string_view(error.what()).find("An anchor changed") == std::string_view::npos) throw;
                }
                auto source = [&](const std::string& table) {
                    auto found = std::find_if(columns.begin(), columns.end(), [&](const auto& item) { return item.table == table; });
                    if (found == columns.end()) throw std::runtime_error("Missing vector experiment fixture table " + table);
                    return *found;
                };
                auto ann = source("dbcowboy_vector_ann");
                try {
                    Database(uri).vectorNeighbors(ann, "", "", "[1,0]", VectorMetric::cosine);
                    throw std::runtime_error("A fixed-dimension column accepted an invalid pasted vector.");
                } catch (const std::runtime_error& error) {
                    if (std::string_view(error.what()).find("requires 3 vector components") == std::string_view::npos) throw;
                }
                auto annAnchor = Database(uri).vectorInspect(ann, "", "").rows.rows.front();
                auto quality = Database(uri).vectorSearchQuality(ann, annAnchor, "", VectorMetric::cosine);
                if (!quality.planned.approximate || quality.exact.approximate || quality.shared < 20 ||
                    quality.exact.rows.size() != 25 || !quality.planned.indexes.contains({"public", "dbcowboy_vector_ann_cosine"}))
                    throw std::runtime_error("The vector experiment did not verify HNSW against its exact baseline.");
                VectorInvestigation bookmark{"", "Fixture", "public", "dbcowboy_vector_ann", "embedding", "", "", 3, 1,
                    VectorBookmark{{"id"}, "[2000]"}, VectorBookmark{{"id"}, "[2700]"}};
                const auto restored = Database(uri).vectorInspect(ann, "", "", &bookmark);
                if (restored.rows.rows.size() != 502 || !restored.rows.truncated || restored.restoredFocus != "[2000]" ||
                    restored.restoredPin != "[2700]" || !restored.notice.empty())
                    throw std::runtime_error("Vector bookmarks beyond the normal sample did not restore.");
                bookmark.focus = VectorBookmark{{"old_key"}, "[2000]"};
                bookmark.pin = VectorBookmark{{"id"}, "[9999]"};
                const auto unavailable = Database(uri).vectorInspect(ann, "", "", &bookmark);
                if (!unavailable.restoredFocus.empty() || !unavailable.restoredPin.empty() ||
                    unavailable.notice.find("saved focus") == std::string::npos || unavailable.notice.find("saved reference") == std::string::npos)
                    throw std::runtime_error("Vector bookmarks reported an unavailable record as restored.");
                const auto missingScope = Database(uri).vectorInspect(ann, "[null,null,\"removed\"]", "", &bookmark);
                if (!missingScope.appliedScope.empty() || missingScope.notice.find("saved embedding space") == std::string::npos)
                    throw std::runtime_error("A removed vector scope was not reported when restoring an investigation.");
                auto pipeline = source("dbcowboy_vector_pipeline");
                const auto linked = Database(uri).vectorHealth(pipeline, R"([null,null,"right"])");
                if (!linked.linked || linked.linked->relation != "public.dbcowboy_vector_documents" ||
                    linked.linked->counts.rows != 4 || linked.linked->counts.embedded != 3 || linked.sampleCount != 4)
                    throw std::runtime_error("Vector health counted embeddings instead of distinct linked records.");
                const auto named = Database(uri).vectorInspect(pipeline, "", "1", nullptr, "linked:id");
                const auto invalid = Database(uri).vectorInspect(pipeline, "", "", nullptr, "row:hidden");
                const auto labeledNeighbors = Database(uri).vectorNeighbors(pipeline, R"([null,null,"right"])", "1", "[1,0,0]",
                    VectorMetric::l2, "linked:id");
                if (named.appliedLabel != "linked:id" || named.rows.rows.size() != 3 ||
                    VectorColorGroups(named.rows.rows).metadata[0].at("linked:title").displayText() != "Anchor document" ||
                    !std::ranges::all_of(named.rows.rows, [](const auto& row) { return row.front() == "1"; }) ||
                    labeledNeighbors.rows.size() != 2 || !std::ranges::all_of(labeledNeighbors.rows, [](const auto& row) { return row.front() == "1"; }) ||
                    invalid.appliedLabel != "" || invalid.notice.find("automatic labels") == std::string::npos)
                    throw std::runtime_error("Vector labels did not follow the readable catalogue or fall back when a label disappeared.");
                auto inspected = Database(uri).vectorInspect(pipeline, "", "");
                const auto& left = inspected.rows.rows.front();
                auto target = std::find_if(inspected.scopes.rows.begin(), inspected.scopes.rows.end(), [&](const auto& space) { return space[0] != left[2]; });
                if (left[0] != "Anchor document" || target == inspected.scopes.rows.end())
                    throw std::runtime_error("The pipeline fixture did not resolve its related source record.");
                const auto candidates = Database(uri).vectorCounterparts(pipeline, left[4], (*target)[0]);
                if (candidates.rows.size() != 2) throw std::runtime_error("The pipeline fixture did not report both counterpart embeddings.");
                const auto ranks = Database(uri).vectorComparePipelines(pipeline, left, candidates.rows.front(), VectorMetric::cosine);
                if (ranks.size() != 3 || ranks[0].label != "Shared document" || ranks[0].left != 1 || ranks[0].right != 2 ||
                    ranks[1].label != "Left document" || ranks[1].right != 0 || ranks[2].label != "Right document" || ranks[2].left != 0)
                    throw std::runtime_error("The pipeline fixture did not match records or report side-specific neighbors.");
            }
            try {
                Database(uri).query("DELETE FROM public.shipments");
            } catch (const std::runtime_error& error) {
                return std::string(error.what()).find("read-only transaction") != std::string::npos ? 0 : 1;
            }
            return 1;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    const bool startupCheck = argc == 2 && std::string(argv[1]) == "--startup-check";
    std::unique_ptr<char, decltype(&g_free)> startupStorage(nullptr, g_free);
    if (startupCheck) {
        startupStorage.reset(g_dir_make_tmp("dbcowboy-startup-XXXXXX", nullptr));
        if (!startupStorage) {
            g_printerr("Could not create isolated startup settings.\n");
            return 1;
        }
    }
    auto app = GTK_APPLICATION(adw_application_new("com.dbcowboy.App",
        startupCheck ? G_APPLICATION_NON_UNIQUE : G_APPLICATION_DEFAULT_FLAGS));
    Workspace workspace{app};
    workspace.startupCheck = startupCheck;
    if (startupStorage) {
        workspace.store = WorkspaceStore(startupStorage.get());
        workspace.store.saveWindowPlacement(Workspace::startupPlacement);
    }
    g_signal_connect(app, "activate", G_CALLBACK(+[](GtkApplication*, gpointer data) {
        auto self = static_cast<Workspace*>(data);
        self->installAppearance();
        self->showWindow();
    }), &workspace);
    auto code = g_application_run(G_APPLICATION(app), workspace.startupCheck ? 1 : argc, argv);
    if (workspace.appearanceCSS)
        g_signal_handlers_disconnect_by_data(adw_style_manager_get_default(), &workspace);
    g_object_unref(app);
    if (startupStorage) {
        std::error_code cleanupError;
        std::filesystem::remove_all(startupStorage.get(), cleanupError);
        if (cleanupError) {
            g_printerr("Could not remove isolated startup settings: %s\n", cleanupError.message().c_str());
            return 1;
        }
    }
    return workspace.startupCheck && !workspace.startupPassed ? 1 : code;
}

