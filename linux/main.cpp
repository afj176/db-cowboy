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

struct Workspace {
    static constexpr WindowPlacement startupPlacement{1200, 740, false};
    struct SurveyPalette {
        const char *paper, *ink, *header, *heading, *line, *field, *accent, *accentText;
        // designs/*.html: status bar, selected row and its left bar, section caps, active tab and its underline.
        const char *statusBar, *selected, *selectedBar, *caps, *tab, *tabLine;
        bool dark;
    };
    static constexpr std::array surveyPalettes{
        SurveyPalette{"#faf9f3", "#183b31", "#073e32", "#ebeee2", "#ced9cf", "#fffdf7", "#c83515", "#ffffff",
            "#e4eadf", "#d7e7d7", "#337556", "#50675b", "#963910", "#c84d20", false},
        SurveyPalette{"#eaf3fc", "#102a4b", "#092a52", "#d6e7fa", "#aec7e3", "#f4f9ff", "#0747c5", "#ffffff",
            "#dbe8f6", "#cfe1f6", "#2b5c9b", "#46607f", "#0747c5", "#0747c5", false},
        SurveyPalette{"#fcefe8", "#361c30", "#421936", "#f4dbd6", "#cfadae", "#fff7f2", "#a63817", "#ffffff",
            "#f3e0d8", "#f2d6cd", "#8a3a2a", "#6c4b56", "#963910", "#c84d20", false},
        SurveyPalette{"#102521", "#e8f0e9", "#0a322a", "#25483d", "#365b4d", "#0b211d", "#f0ad49", "#102521",
            "#0b1d19", "#24493d", "#6fbf95", "#9fb8a9", "#f0ad49", "#f0ad49", true},
        SurveyPalette{"#121e32", "#eff4ff", "#0a1428", "#253654", "#405577", "#0e192d", "#9aafff", "#0a1428",
            "#0c1629", "#253a5e", "#9aafff", "#a3b3d1", "#c5d0ff", "#9aafff", true},
    };
    static_assert(surveyPalettes.size() + 1 == appearanceKeys.size());
    std::unique_ptr<GtkCssProvider, decltype(&g_object_unref)> appearanceCSS{nullptr, g_object_unref};
    WorkspaceAppearance appearance = WorkspaceAppearance::system;
    GtkApplication* app;
    GtkWidget *notebook{}, *explain{}, *exportButton{}, *extensions{}, *activity{}, *vectors{}, *historyButton{};
    GtkWidget *largestTablesButton{}, *idleIndexesButton{};
    GtkWidget *window{}, *entry{}, *connect{}, *objects{}, *title{}, *status{}, *output{}, *run{};
    // Engine workspaces hosted as main-window pages (commands.inc), and their saved connections.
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
    GtkWidget *pgToolbar{}, *pgHeaderScope{}, *engineHeaderScope{}, *engineStatus{};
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

