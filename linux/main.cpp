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
#include "ssh_host_keys.hpp"
#include "engine_connections.hpp"
#include "mongo_view.hpp"
#include "redis_view.hpp"
#include "sqlite_view.hpp"
#include "mysql_view.hpp"
#include "arango_view.hpp"
#include "cql_view.hpp"
#include "extension_guide.hpp"
#include "rowdy_art.hpp"
#include "ui_helpers.hpp"
#include "relationship_diagram.hpp"

#include <gtk/gtk.h>
#include <adwaita.h>
#include <fontconfig/fontconfig.h>
#include <pango/pangocairo.h>
#include <pango/pangofc-fontmap.h>

#include <fstream>
#include <functional>
#include <future>
#include <filesystem>
#include <iostream>
#include <limits>
#include <map>
#include <numeric>
#include <ranges>
#include <set>
#include <sys/wait.h>
#include <unistd.h>
#include <thread>
#include <array>

namespace {
// The table view switch (the Trail Map design · PostgreSQL): Rows / Structure / Indexes / Keys (foreign keys) / Relations / Overview.
constexpr std::array relationTitles{"Rows", "Structure", "Indexes", "Keys", "Relations", "Overview"};
constexpr int resultGridFirstDataColumn = 2;

struct Workspace {
    static constexpr WindowPlacement startupPlacement{1200, 740, false};
    // the Trail Map design tokens: Light (default) and Dark (Pine Night). High contrast keeps the system colours.
    struct TrailPalette {
        const char *paper, *surface, *sunk, *inspector, *track, *line, *rowLine, *strong;
        const char *ink, *ink2, *ink3, *rail, *accent, *accentHover, *accentText, *ok, *okSoft, *okLine, *okText;
        const char *selected, *gridHeader, *productionText, *productionBack, *hover, *field;
        bool dark;
    };
    static constexpr std::array trailPalettes{
        TrailPalette{"#F7F5EF", "#FFFFFF", "#F1EEE6", "#FBFAF6", "#EFEDE5", "#E2DED3", "#EAE7DE", "#CFCAB9",
            "#17221D", "#4B5A52", "#5B6A62", "#0E3B30", "#C2461B", "#A63A15", "#FFFFFF", "#1F7A6A", "#EEF5F1", "#BFD9CF", "#17604F",
            "#F3F7F4", "#F6F4EE", "#9A3412", "#FBE7DC", "#E9E6DC", "#FBFAF6", false},
        TrailPalette{"#111C18", "#16241F", "#0F1915", "#0F1915", "#18271F", "#1C2B25", "#22342D", "#2E433A",
            "#E8EFEA", "#A9B8B0", "#93A59C", "#0A1512", "#F0A27A", "#F7C2A6", "#2A1206", "#4FC3A1", "#142E25", "#2D5446", "#8FDCC0",
            "#1F3A31", "#1B2C25", "#2A1206", "#F0A27A", "#1D2E28", "#16241F", true},
    };
    static_assert(trailPalettes.size() + 1 == appearanceKeys.size());
    std::unique_ptr<GtkCssProvider, decltype(&g_object_unref)> appearanceCSS{nullptr, g_object_unref};
    WorkspaceAppearance appearance = WorkspaceAppearance::system;
    GtkApplication* app;
    GtkWidget *notebook{}, *explain{}, *exportButton{}, *historyButton{};
    GtkWidget *window{}, *objects{}, *title{}, *status{}, *output{}, *run{}, *endpoint{};
    // Engine workspaces hosted in the shell (commands.inc), and their saved connections.
    struct EngineSlot {
        std::string key, engine;
        GtkWidget* frame;
        EnginePage* view;
        std::function<bool()> close;
    };
    std::vector<EngineSlot> enginePages;
    MongoView* mongoView{};
    RedisView* redisView{};
    SqliteView* sqliteView{};
    MySqlView* mySqlView{};
    CqlView* cqlView{};
    ArangoView* arangoView{};
    EngineConnectionLibrary engineConnections;
    int engineHomeListener = 0;
    // The shell (the Trail Map design · Layout): rail, sidebar, tab strip, object header, inspector and status bar.
    GtkWidget *rail{}, *railBadges{}, *railHome{}, *appearanceButton{};
    std::string railSignature;
    GtkWidget *sidebarColumn{}, *sidebarStack{}, *sidebarName{}, *sidebarDot{}, *sidebarDetail{}, *sidebarProduction{};
    GtkWidget *connectionMenu{}, *connectionStack{};
    GtkWidget *tabStrip{}, *tabsBox{}, *newTabButton{}, *inspectorToggle{};
    std::string tabSignature;
    GtkWidget *objectHeader{}, *objectCrumb{}, *objectKind{}, *objectMeta{};
    GtkWidget *accessPill{}, *accessTitle{}, *accessHint{}, *accessStack{};
    GtkWidget *inspectorColumn{}, *inspectorStack{}, *productionCard{};
    GtkWidget *statusBar{}, *statusDot{}, *statusConnection{}, *statusAccessLabel{}, *engineStatus{}, *engineNotice{}, *engineCancel{};
    std::vector<GBinding*> engineBindings;
    GtkWidget *headerSearch{};
    bool inspectorHidden = false;
    // PostgreSQL workbench: a table (or catalogue) tab beside the SQL tabs.
    enum class PgMode { query, table };
    PgMode pgMode = PgMode::query;
    struct TableTab {
        std::string crumb, heading, kind, meta;
        Result result;
        std::optional<Relation> browsed, inspected;
    };
    std::optional<TableTab> tableTab;
    GtkWidget *pgSidebar{}, *extensionList{}, *historyList{}, *toolList{};
    GtkWidget *viewRow{}, *sqlArea{}, *resultBar{}, *resultSummary{}, *resultStack{}, *chartArea{}, *chartKind{};
    GtkWidget *resultViewSwitch{}, *chartTableButton{}, *chartChartButton{}, *chartExport{};
    bool showingChart = false;
    GtkWidget *inspector{}, *pgInspectorStack{};
    GtkWidget* cellMenu{};
    GtkWidget *profileNotice{}, *profileName{}, *profileProduction{}, *profilePasswordPolicy{}, *profileEditor{}, *profileRemove{};
    GtkWidget* passwordPrompt{};
    // The PostgreSQL address and password the next Connect uses (from a saved connection or New connection).
    std::string addressDraft, passwordDraft, selectedProfileId;
    bool activeProduction = false;
    GtkWidget *writeToggle{}, *stageInsert{}, *stageUpdate{}, *stageDelete{}, *reviewButton{};
    GtkWidget *stagedChangesBar{}, *stagedChangesLabel{}, *discardChangesButton{};
    GtkWidget* chartButton{};
    GtkWidget* relationshipButton{};
    GtkWidget* explorerSearch{};
    GtkWidget* refreshSchemaButton{};
    GtkWidget* refreshTableButton{};
    GtkWidget* commandsButton{};
    GtkWidget* appearancePicker{};
    GtkWidget *previousPage{}, *nextPage{}, *pageSummary{}, *rowActions{};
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
    GtkWidget *mainPages{}, *homePage{}, *homeRecentConnections{}, *homeEyebrow{};
    GtkWidget *findObjectArt{}, *objectsEmpty{};
    bool explorerHidden = false;
    std::string serverVersion;
    GtkWidget *homeInsights{}, *homeFactsLabel{};
    std::vector<ExtensionInsight::Destination> installedDestinations;
    std::string homeConnectionSignature;
    std::uint64_t homeRequest = 0;
    std::optional<std::uint64_t> homeFactsGeneration;
    GtkWidget* displayedQueryEditor{};
    bool updatingResults = false;
    std::array<GtkWidget*, relationTitles.size()> relationTabs{};
    GtkWidget* relationSwitch{};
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

    // Member functions, grouped by area. Each file is part of this struct body, in this order.
    #include "workspace/state_appearance.inc"
    #include "workspace/home.inc"
    #include "workspace/tasks.inc"
    #include "workspace/results.inc"
    #include "workspace/connection.inc"
    #include "workspace/tabs_drafts.inc"
    #include "workspace/commands.inc"
    #include "workspace/relationships_library.inc"
    #include "workspace/profiles.inc"
    #include "workspace/sql_run.inc"
    #include "workspace/activity.inc"
    #include "workspace/vector_lab.inc"
    #include "workspace/extensions.inc"
    #include "workspace/row_edits.inc"
    #include "workspace/documents.inc"
    #include "workspace/startup_checks.inc"
    #include "workspace/window.inc"
};

#include "selftest/checks.inc"
#include "selftest/engine_connections.inc"
#include "selftest/cql.inc"
#include "selftest/arango.inc"
#include "selftest/mysql.inc"
#include "selftest/sqlite.inc"
#include "selftest/redis.inc"
#include "selftest/mongo.inc"
#include "selftest/postgres.inc"
}

namespace {
// Manrope (the Trail Map design · Tokens; SIL Open Font License) ships inside the binary.
// Fontconfig reads fonts from files, so it is written once to the user's cache and added as an application font;
// when that is not possible the system UI font is used.
void registerBundledFonts() {
    std::unique_ptr<GBytes, decltype(&g_bytes_unref)> bytes(
        g_resources_lookup_data("/com/dbcowboy/App/Fonts/Manrope.ttf", G_RESOURCE_LOOKUP_FLAGS_NONE, nullptr), g_bytes_unref);
    if (!bytes) return;
    gsize size = 0;
    const auto data = static_cast<const char*>(g_bytes_get_data(bytes.get(), &size));
    const auto directory = std::filesystem::path(g_get_user_cache_dir()) / "db-cowboy" / "fonts";
    const auto file = directory / "Manrope.ttf";
    std::error_code error;
    if (!std::filesystem::exists(file, error) || std::filesystem::file_size(file, error) != size) {
        std::filesystem::create_directories(directory, error);
        if (!g_file_set_contents(file.c_str(), data, static_cast<gssize>(size), nullptr)) return;
    }
    if (!FcConfigAppFontAddFile(FcConfigGetCurrent(), reinterpret_cast<const FcChar8*>(file.c_str()))) return;
    if (auto map = pango_cairo_font_map_get_default(); PANGO_IS_FC_FONT_MAP(map))
        pango_fc_font_map_config_changed(PANGO_FC_FONT_MAP(map));
}
}

int main(int argc, char** argv) {
    if (argc == 2) {
        const std::string_view command(argv[1]);
        if (command == "--check-cql") return runCqlCheck();
        if (command == "--check-arango") return runArangoCheck();
        if (command == "--check-mysql") return runMySqlCheck();
        if (command == "--check-sqlite") return runSqliteCheck();
        if (command == "--check-redis") return runRedisCheck();
        if (command == "--check-mongo") return runMongoCheck();
        if (command == "--check") return runPostgresCheck();
        if (command == "--check-connections") return runConnectionsCheck();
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
    registerBundledFonts();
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

