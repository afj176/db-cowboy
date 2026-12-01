// `dbcowboy --check-sqlite`. Included inside main.cpp's anonymous namespace.
// Reviewed row edits on SQLite (README, SQLite row edits), on a file this check builds: a rowid table with generated
// columns and typed values, a WITHOUT ROWID table, a view and a virtual table. Part of `dbcowboy --check-sqlite`.
void checkSqliteEdits() {
    using EngineChanges::Cell;
    using EngineChanges::Change;
    using EngineChanges::Kind;
    auto require = [](bool value, const std::string& error) { if (!value) throw std::runtime_error("SQLite row edits: " + error); };
    const std::unique_ptr<char, decltype(&g_free)> made(g_dir_make_tmp("dbcowboy-edits-XXXXXX", nullptr), g_free);
    require(made != nullptr, "could not create a temporary folder.");
    struct Cleanup {
        std::filesystem::path directory;
        ~Cleanup() {
            std::error_code error;
            std::filesystem::permissions(directory, std::filesystem::perms::owner_all, std::filesystem::perm_options::add, error);
            std::filesystem::remove_all(directory, error);
        }
    } cleanup{made.get()};
    const auto file = cleanup.directory / "edits.db";
    // A plain read-write connection, as another program would have: builds the file and changes it behind the workspace.
    const auto plain = [&](const std::string& sql) {
        sqlite3* raw = nullptr;
        const auto opened = sqlite3_open_v2(file.c_str(), &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
        std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> db(raw, sqlite3_close_v2);
        char* message = nullptr;
        if (opened != SQLITE_OK || sqlite3_exec(db.get(), sql.c_str(), nullptr, nullptr, &message) != SQLITE_OK) {
            const std::string text = message ? message : sqlite3_errmsg(db.get());
            sqlite3_free(message);
            throw std::runtime_error("SQLite row edits fixture: " + text);
        }
    };
    // One value from the plain connection, with its storage class: "real:0.5", "null", "text:tied".
    const auto value = [&](const std::string& sql) {
        sqlite3* raw = nullptr;
        sqlite3_open_v2(file.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr);
        std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> db(raw, sqlite3_close_v2);
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(db.get(), sql.c_str(), -1, &statement, nullptr) != SQLITE_OK)
            throw std::runtime_error(std::string("SQLite row edits fixture: ") + sqlite3_errmsg(db.get()));
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> held(statement, sqlite3_finalize);
        if (sqlite3_step(statement) != SQLITE_ROW) return std::string("none");
        const auto type = sqlite3_column_type(statement, 0);
        if (type == SQLITE_NULL) return std::string("null");
        const auto text = reinterpret_cast<const char*>(sqlite3_column_text(statement, 0));
        return std::string(type == SQLITE_INTEGER ? "integer:" : type == SQLITE_FLOAT ? "real:" : type == SQLITE_BLOB ? "blob:" : "text:") + text;
    };
    const auto fingerprint = [&] {
        std::string bytes;
        for (const char* suffix : {"", "-wal", "-journal"}) {
            gchar* contents = nullptr;
            gsize length = 0;
            if (g_file_get_contents((file.string() + suffix).c_str(), &contents, &length, nullptr)) bytes.append(contents, length);
            g_free(contents);
            bytes += '|';
        }
        struct stat attributes {};
        ::stat(file.c_str(), &attributes);
        return bytes + std::to_string(attributes.st_mtim.tv_sec) + "." + std::to_string(attributes.st_mtim.tv_nsec);
    };
    plain(R"sql(
        CREATE TABLE items (
            id INTEGER PRIMARY KEY, name TEXT NOT NULL, price REAL, qty INTEGER DEFAULT 1, data BLOB, note TEXT,
            doubled REAL GENERATED ALWAYS AS (price * 2) VIRTUAL, shout TEXT GENERATED ALWAYS AS (upper(name)) STORED);
        INSERT INTO items (id, name, price, qty, data, note) VALUES
            (1, 'Saddle', 2.5, 3, X'00FF10', NULL), (2, 'Lasso', 0.1, 1, X'CAFE', 'coiled'), (3, 'Spurs', NULL, NULL, NULL, 'x');
        CREATE TABLE lanes (zone TEXT, code INTEGER, name TEXT, PRIMARY KEY (zone, code)) WITHOUT ROWID;
        INSERT INTO lanes VALUES ('north', 1, 'North'), ('north', 2, 'North east'), ('south', 1, 'South');
        CREATE VIEW item_names AS SELECT id, name FROM items;
        CREATE VIRTUAL TABLE notes USING fts5(body);
        INSERT INTO notes VALUES ('a note');
    )sql");
    const SqliteWorkspace sqlite(file);
    const auto untouched = fingerprint();

    // Off, browsing and staging only read: the file is byte for byte and time for time the same.
    const auto overview = sqlite.discover(nullptr);
    const auto relation = [&](const char* name) {
        const auto found = std::ranges::find(overview.relations, name, &SqliteWorkspace::Relation::name);
        require(found != overview.relations.end(), std::string("the fixture has no ") + name + ".");
        return *found;
    };
    const auto items = sqlite.browse(relation("items"), 0, nullptr), lanes = sqlite.browse(relation("lanes"), 0, nullptr);
    const auto names = sqlite.browse(relation("item_names"), 0, nullptr);
    require(items.columns.size() == 8 && items.snapshots.size() == 3 && Cell::decode(items.snapshots[1]) == std::vector<Cell>{{Cell::Type::integer, "2"}},
        "rowid table rows didn't carry their rowid.");
    require(lanes.snapshots.size() == 3 && lanes.columns.size() == 3 &&
        Cell::decode(lanes.snapshots[1]) == std::vector<Cell>{{Cell::Type::text, "north"}, {Cell::Type::integer, "2"}},
        "WITHOUT ROWID rows didn't carry their typed primary key.");
    require(names.snapshots.empty() && names.rows.size() == 3, "view rows carried keys.");
    const auto itemTable = sqlite.describe("items", nullptr), laneTable = sqlite.describe("lanes", nullptr);
    require(itemTable.keyed() && itemTable.rowid && itemTable.key == std::vector<std::string>{"rowid"} &&
        itemTable.column("doubled")->generated && itemTable.column("shout")->generated && itemTable.column("id")->autoIncrement &&
        !itemTable.column("name")->nullable && itemTable.column("qty")->hasDefault, "the rowid table was described wrongly.");
    const auto insertable = itemTable.assignable(Kind::insert);
    require(insertable.size() == 6 && std::ranges::none_of(insertable, &EngineChanges::Column::generated),
        "generated columns were offered for assignment.");
    require(laneTable.keyed() && !laneTable.rowid && laneTable.key == std::vector<std::string>{"zone", "code"} &&
        laneTable.assignable(Kind::update).size() == 1, "the WITHOUT ROWID table was described wrongly.");
    const auto view = sqlite.describe("item_names", nullptr), virtualTable = sqlite.describe("notes", nullptr);
    require(view.readOnly == EngineChanges::viewReason() && virtualTable.readOnly == EngineChanges::virtualReason() && !virtualTable.insertable(),
        "a view or virtual table wasn't refused with its reason.");
    auto lasso = sqlite.capture("items", Kind::update, Cell::decode(items.snapshots[1]), nullptr);
    require(lasso.original.size() == 8 && *lasso.originalValue("price") == Cell{Cell::Type::real, "0.10000000000000001"} &&
        *lasso.originalValue("data") == Cell{Cell::Type::blob, std::string("\xCA\xFE", 2)} && lasso.originalValue("doubled")->type == Cell::Type::real,
        "the staged original wasn't captured with its storage classes.");
    auto northEast = sqlite.capture("lanes", Kind::remove, Cell::decode(lanes.snapshots[1]), nullptr);
    require(fingerprint() == untouched, "browsing or staging changed the file.");

    // A batch across both tables, applied in one transaction and read back.
    Change rope{Kind::insert, "items", {{"name", "Rope"}, {"price", "7.25"}, {"note", std::nullopt}}, {}, {}};
    lasso.values = {{"note", "tied"}, {"price", "0.5"}};
    auto south = sqlite.capture("lanes", Kind::update, {{Cell::Type::text, "south"}, {Cell::Type::integer, "1"}}, nullptr);
    south.values = {{"name", "Southbound"}};
    const auto preview = SqliteWorkspace::statements(itemTable, lasso);
    require(preview.size() == 1 && preview[0].sql.starts_with("UPDATE main.\"items\" SET \"note\" = ?, \"price\" = ? WHERE \"rowid\" = ? AND \"id\" IS ?") &&
        preview[0].sql.find("\"doubled\" IS ?") != std::string::npos && preview[0].parameters.size() == 11 &&
        preview[0].parameters[0] == "'tied'" && preview[0].parameters[2] == "2" && preview[0].parameters[7] == "X'CAFE'",
        "the reviewed statement or its parameters were wrong: " + (preview.empty() ? std::string() : preview[0].text()));
    bool refused = false;
    try { SqliteWorkspace::statements(itemTable, Change{Kind::insert, "items", {{"doubled", "1"}}, {}, {}}); }
    catch (const std::runtime_error& error) { refused = std::string_view(error.what()).find("generated column") != std::string_view::npos; }
    require(refused, "a generated column was assignable.");
    sqlite.apply({rope, lasso, northEast, south}, nullptr);
    require(value("SELECT qty FROM items WHERE name = 'Rope'") == "integer:1" && value("SELECT price FROM items WHERE name = 'Rope'") == "real:7.25" &&
        value("SELECT shout FROM items WHERE name = 'Rope'") == "text:ROPE" && value("SELECT note FROM items WHERE id = 2") == "text:tied" &&
        value("SELECT price FROM items WHERE id = 2") == "real:0.5" && value("SELECT count(*) FROM lanes WHERE zone = 'north'") == "integer:1" &&
        value("SELECT name FROM lanes WHERE zone = 'south'") == "text:Southbound", "the applied batch didn't read back.");

    // Setting a value it already has still changes one row.
    auto spurs = sqlite.capture("items", Kind::update, {{Cell::Type::integer, "3"}}, nullptr);
    spurs.values = {{"name", "Spurs"}};
    sqlite.apply({spurs}, nullptr);

    // A row changed by another program between staging and apply: the whole batch rolls back, the file as it was.
    auto saddle = sqlite.capture("items", Kind::update, {{Cell::Type::integer, "1"}}, nullptr);
    saddle.values = {{"note", "conflict"}};
    const auto spursGone = sqlite.capture("items", Kind::remove, {{Cell::Type::integer, "3"}}, nullptr);
    plain("UPDATE items SET qty = 9 WHERE id = 1");
    const auto beforeConflict = fingerprint();
    std::string conflict;
    try { sqlite.apply({spursGone, saddle}, nullptr); }
    catch (const std::runtime_error& error) { conflict = error.what(); }
    require(conflict.find("a row may have changed; the entire batch was rolled back") != std::string::npos,
        "a conflicting batch wasn't refused: " + conflict);
    require(value("SELECT name FROM items WHERE id = 3") == "text:Spurs" && value("SELECT note FROM items WHERE id = 1") == "null" &&
        fingerprint().substr(0, beforeConflict.rfind('|')) == beforeConflict.substr(0, beforeConflict.rfind('|')),
        "a rolled-back batch changed the file.");

    // Read-only files and folders are refused before anything is opened for writing. Root may write anyway, so the
    // check runs as nobody when it is root.
    const auto unprivileged = [&](const std::function<std::string()>& attempt) {
        if (::geteuid() != 0) return attempt();
        int pipe[2];
        if (::pipe(pipe) != 0) throw std::runtime_error("SQLite row edits: could not run as an unprivileged user.");
        const auto child = ::fork();
        if (child == 0) {
            ::close(pipe[0]);
            std::string message = "could not drop privileges";
            if (::setgid(65534) == 0 && ::setuid(65534) == 0) message = attempt();
            [[maybe_unused]] const auto written = ::write(pipe[1], message.data(), message.size());
            ::_exit(0);
        }
        ::close(pipe[1]);
        std::string message;
        char buffer[512];
        for (ssize_t read; (read = ::read(pipe[0], buffer, sizeof buffer)) > 0;) message.append(buffer, static_cast<size_t>(read));
        ::close(pipe[0]);
        int status = 0;
        ::waitpid(child, &status, 0);
        return message;
    };
    const auto attemptInsert = [&] {
        try { sqlite.apply({rope}, nullptr); return std::string("applied"); }
        catch (const std::exception& error) { return std::string(error.what()); }
    };
    namespace fs = std::filesystem;
    const auto readable = fs::perms::owner_read | fs::perms::group_read | fs::perms::others_read;
    const auto folder = readable | fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec;
    fs::permissions(cleanup.directory, folder | fs::perms::owner_write);
    fs::permissions(file, readable);
    const auto fileRefusal = unprivileged(attemptInsert);
    require(fileRefusal.find("The SQLite file isn't writable") != std::string::npos, "a read-only file wasn't refused: " + fileRefusal);
    fs::permissions(file, readable | fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write);
    fs::permissions(cleanup.directory, folder);
    const auto folderRefusal = unprivileged(attemptInsert);
    require(folderRefusal.find("folder holding the SQLite file isn't writable") != std::string::npos, "a read-only folder wasn't refused: " + folderRefusal);
    fs::permissions(cleanup.directory, fs::perms::owner_all);
    fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write);
    require(value("SELECT count(*) FROM items WHERE name = 'Rope'") == "integer:1", "a refused batch wrote to the file.");

    // A file replaced since it was opened is never written.
    fs::rename(file, cleanup.directory / "moved.db");
    fs::copy_file(cleanup.directory / "moved.db", file);
    std::string replaced;
    try { sqlite.apply({rope}, nullptr); }
    catch (const std::runtime_error& error) { replaced = error.what(); }
    require(replaced.find("Reopen it to continue") != std::string::npos, "a replaced file was written: " + replaced);
    std::vector<Change> tooMany(EngineChanges::batchLimit + 1, rope);
    try { sqlite.apply(tooMany, nullptr); replaced.clear(); }
    catch (const std::runtime_error& error) { replaced = error.what(); }
    require(replaced.find("at most 1,000") != std::string::npos, "an oversized batch was accepted.");
}

int runSqliteCheck() {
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
            // Space: dbstat and the page walk agree on every b-tree, and the dropped scratch table left free pages.
            const auto measured = sqlite.space(nullptr), counted = sqlite.space(nullptr, true);
            require(measured.measured && counted.measured && measured.freePages > 50 && measured.items.size() == counted.items.size() &&
                std::ranges::all_of(measured.items, [&](const auto& item) {
                    return std::ranges::any_of(counted.items, [&](const auto& other) {
                        return other.name == item.name && other.pages == item.pages && other.unused == item.unused && other.payload == item.payload;
                    });
                }) && std::ranges::any_of(measured.items, [](const auto& item) { return item.name == "shipment\"sort" && item.kind == "index" && item.table == "ship\"ments"; }),
                "The SQLite page walk disagreed with dbstat, or the space fixture is missing free pages.");
            const auto spaceReport = SqliteSpace::report(measured);
            require(spaceReport.figure && std::ranges::any_of(spaceReport.figure->marks, [](const auto& mark) { return mark.kind == "Rect" && mark.role == "accent"; }) &&
                spaceReport.caption.find("VACUUM") != std::string::npos && spaceReport.sections.at(0).table.rows.size() == measured.items.size(),
                "The SQLite space report was incomplete.");
            // Capabilities: the build's features, the file's settings, and clean quick and foreign-key checks.
            const auto capable = sqlite.capabilities(nullptr);
            const auto capableReport = SqliteCapabilities::report(capable, "fixture.db");
            require(!capable.version.empty() && SqliteCapabilities::hasOption(capable, "ENABLE_FTS5") && capable.settings.at("journal_mode") == "delete" &&
                capable.settings.at("encoding") == "UTF-8" && capable.virtualTables.empty() && capable.quickCheck == std::vector<std::string>{"ok"} &&
                capable.foreignKeyProblems.empty() && SqliteCapabilities::has(capable, SqliteCapabilities::features()[2]) &&
                std::ranges::count(capableReport.figure->marks, std::string("Rect"), &FigureMark::kind) == static_cast<long>(SqliteCapabilities::features().size()) &&
                SqliteCapabilities::moduleOf("CREATE VIRTUAL TABLE docs USING FTS5(body)") == "fts5" &&
                SqliteCapabilities::readable(capable, "fts5") == "Yes" && SqliteCapabilities::readable(capable, "vec0").starts_with("Needs"),
                "SQLite capabilities were read wrongly.");
            // Full-text search: a separate file with an FTS5 table (external content), an FTS4 table and a contentless one.
            {
                const auto searchFile = std::filesystem::path(isolated.get()) / "fts.db";
                struct Removed { std::filesystem::path path; ~Removed() { std::error_code error; std::filesystem::remove(path, error); } } removed{searchFile};
                sqlite3* seed = nullptr;
                require(sqlite3_open(searchFile.c_str(), &seed) == SQLITE_OK, "Could not create the SQLite full-text fixture.");
                const auto made = sqlite3_exec(seed, R"sql(
                    CREATE TABLE notes (id INTEGER PRIMARY KEY, title TEXT, body TEXT);
                    INSERT INTO notes (title, body) VALUES
                      ('Harbour delay', 'The parcel shipment waits at the harbour for customs.'),
                      ('Rail freight', 'A shipment of parcels left by rail; the parcel count matched.'),
                      ('Warehouse', 'Nothing to report from the warehouse.'),
                      ('Customs', 'Customs cleared the parcel shipment after a shipment check and a parcel check.');
                    CREATE VIRTUAL TABLE "note ""search""" USING fts5(title, body, content='notes', content_rowid='id', tokenize = 'porter unicode61');
                    INSERT INTO "note ""search""" (rowid, title, body) SELECT id, title, body FROM notes;
                    CREATE VIRTUAL TABLE old_search USING fts4(body);
                    CREATE VIRTUAL TABLE bare USING fts5(body, content='');
                )sql", nullptr, nullptr, nullptr);
                sqlite3_close(seed);
                require(made == SQLITE_OK, "Could not fill the SQLite full-text fixture.");
                auto bytes = [](const std::filesystem::path& path) {
                    std::ifstream in(path, std::ios::binary);
                    return std::string(std::istreambuf_iterator<char>(in), {});
                };
                const auto searchBefore = bytes(searchFile);
                const SqliteWorkspace searching(searchFile);
                const auto fts = searching.searchTables(nullptr);
                const auto noted = std::ranges::find(fts.tables, std::string("note \"search\""), &SqliteSearch::Table::name);
                require(fts.fts5 && fts.tables.size() == 3 && noted != fts.tables.end() && noted->module == "fts5" && noted->tokenizer == "porter unicode61" &&
                    noted->content == std::optional<std::string>("notes") && noted->rows == 4 && noted->columns == std::vector<std::string>{"title", "body"} &&
                    std::ranges::any_of(fts.tables, [](const auto& t) { return t.name == "old_search" && t.module == "fts4" && t.tokenizer == "simple" && !t.content; }) &&
                    std::ranges::any_of(fts.tables, [](const auto& t) { return t.name == "bare" && t.content == std::optional<std::string>(""); }),
                    "SQLite full-text tables were read wrongly.");
                // Porter stemming finds "parcels" for "parcel"; the customs note mentions both words most, so it ranks first.
                const auto found = searching.fullText("note \"search\"", "parcel shipment", 20, nullptr);
                const auto searchReport = SqliteSearch::report(fts, &found, "");
                require(found.hits.size() == 3 && found.hits[0].label == "Customs" && std::ranges::all_of(found.hits, [](const auto& h) { return h.score < 0; }) &&
                    found.hits[0].score <= found.hits[1].score && found.hits[1].score <= found.hits[2].score &&
                    std::ranges::any_of(found.hits, [](const auto& h) { return h.label == "Rail freight"; }) &&
                    found.hits[0].snippet.find("[parcel]") != std::string::npos &&
                    std::ranges::any_of(found.hits[0].fields, [](const auto& f) { return f.first == "body" && f.second.starts_with("Customs cleared"); }) &&
                    searchReport.sections.at(0).title == "Matches" && searchReport.sections[0].table.rows.size() == 3 &&
                    std::ranges::count_if(searchReport.figure->marks, [](const auto& m) { return m.kind == "Rect" && (m.role == "accent" || m.role == "teal"); }) == 3 &&
                    searchReport.caption.find("bm25") != std::string::npos,
                    "SQLite full-text search was wrong.");
                const auto title = searching.fullText("note \"search\"", "title:warehouse", 20, nullptr);
                require(title.hits.size() == 1 && title.hits[0].label == "Warehouse" && searching.fullText("note \"search\"", "zebra", 20, nullptr).hits.empty(),
                    "SQLite full-text column filters or empty searches were wrong.");
                try {
                    (void)searching.fullText("note \"search\"", "AND OR (", 20, nullptr);
                    throw std::logic_error("SQLite accepted a malformed full-text search.");
                } catch (const std::invalid_argument& error) {
                    if (!std::string_view(error.what()).starts_with("SQLite couldn't read that search")) throw;
                }
                require(SearchHits::parseVector("[1, -2.5e-1, 3]") == std::vector<double>{1, -0.25, 3} && SearchHits::parseVector("0.5 0.25").size() == 2 &&
                    SearchHits::vectorText({0.5, -1}) == "[0.5,-1]" && SearchHits::float32({1.0}) == std::string("\0\0\x80\x3f", 4),
                    "Pasted vectors were read wrongly.");
                for (const char* bad : {"", "[1, x]", "[1, NaN]"}) {
                    try { (void)SearchHits::parseVector(bad); throw std::logic_error(std::string("A malformed vector was accepted: ") + bad); }
                    catch (const std::runtime_error&) {}
                }
                require(bytes(searchFile) == searchBefore, "Searching changed the SQLite file.");
            }
            // JSON columns, R*Tree, table traits, triggers and views: a separate file with one of each, analysed.
            {
                const auto extrasFile = std::filesystem::path(isolated.get()) / "extras.db";
                struct Removed { std::filesystem::path path; ~Removed() { std::error_code error; std::filesystem::remove(path, error); } } removed{extrasFile};
                sqlite3* seed = nullptr;
                require(sqlite3_open(extrasFile.c_str(), &seed) == SQLITE_OK, "Could not create the SQLite extras fixture.");
                const auto made = sqlite3_exec(seed, R"sql(
                    CREATE TABLE orders (id INTEGER PRIMARY KEY AUTOINCREMENT, customer TEXT NOT NULL, payload TEXT, total REAL,
                      total_cents INTEGER GENERATED ALWAYS AS (CAST(total * 100 AS INTEGER)) VIRTUAL,
                      label TEXT GENERATED ALWAYS AS (upper(customer)) STORED);
                    INSERT INTO orders (customer, payload, total) VALUES
                      ('ada', '{"items":[{"sku":"A-1","qty":2},{"sku":"B-7","qty":1}],"ship":{"city":"Leeds","express":true},"note":null}', 12.5),
                      ('bo', '{"items":[],"ship":{"city":"York","express":false}}', 3),
                      ('cy', '[1,2,3]', 7),
                      ('di', NULL, 1);
                    CREATE TABLE plain (id INTEGER PRIMARY KEY, word TEXT, number TEXT);
                    INSERT INTO plain (word, number) VALUES ('hello', '5'), ('x', '6'), ('y', '7');
                    CREATE TABLE readings (sensor TEXT, at INTEGER, value REAL, PRIMARY KEY (sensor, at)) STRICT, WITHOUT ROWID;
                    INSERT INTO readings VALUES ('s1', 1, 0.5), ('s1', 2, 0.7), ('s2', 1, 0.1);
                    CREATE TABLE "kind""s" (k TEXT) STRICT;
                    CREATE INDEX orders_customer ON orders (customer);
                    CREATE INDEX orders_total ON orders (total, customer);
                    CREATE VIEW big_orders AS SELECT id, customer FROM orders WHERE total > 5;
                    CREATE VIEW big_names AS SELECT b.customer, p.word FROM big_orders b JOIN plain p ON p.id = b.id;
                    CREATE TRIGGER orders_audit AFTER INSERT ON orders FOR EACH ROW WHEN NEW.total > 100 BEGIN INSERT INTO plain (word) VALUES (NEW.customer); END;
                    CREATE TRIGGER "keep readings" BEFORE DELETE ON readings BEGIN SELECT RAISE(ABORT, 'readings are kept'); END;
                    CREATE TRIGGER big_orders_insert INSTEAD OF INSERT ON big_orders BEGIN
                      INSERT INTO orders (customer, total) VALUES (NEW.customer, 10);
                      UPDATE plain SET word = CASE WHEN id = 1 THEN 'x' ELSE word END WHERE id = 1;
                    END;
                    CREATE TRIGGER orders_touch AFTER UPDATE OF total, customer ON orders BEGIN UPDATE "plain" SET number = '0' WHERE id = NEW.id; END;
                    ANALYZE;
                    CREATE INDEX plain_word ON plain (word);
                )sql", nullptr, nullptr, nullptr);
                const bool rtreeBuilt = made == SQLITE_OK && sqlite3_exec(seed, R"sql(
                    CREATE VIRTUAL TABLE zones USING rtree(id, minX, maxX, minY, maxY, +name);
                    INSERT INTO zones VALUES (1, 0, 10, 0, 10, 'north'), (2, 5, 15, 5, 15, 'middle'), (3, 20, 30, 0, 5, 'east');
                    CREATE VIRTUAL TABLE spans USING rtree_i32(id, lo, hi);
                    INSERT INTO spans VALUES (1, 0, 4), (2, 2, 6), (3, 10, 12);
                    CREATE VIRTUAL TABLE cubes USING rtree(id, x0, x1, y0, y1, z0, z1);
                    INSERT INTO cubes VALUES (7, 0, 1, 0, 1, 0, 1);
                )sql", nullptr, nullptr, nullptr) == SQLITE_OK;
                // No R*Tree in this build: write the definition alone, as a file made elsewhere would have it.
                const bool defined = rtreeBuilt || (made == SQLITE_OK && sqlite3_exec(seed, R"sql(
                    PRAGMA writable_schema=ON;
                    INSERT INTO sqlite_schema VALUES ('table', 'zones', 'zones', 0, 'CREATE VIRTUAL TABLE zones USING rtree(id, minX, maxX, minY, maxY, +name)');
                    PRAGMA writable_schema=OFF;
                )sql", nullptr, nullptr, nullptr) == SQLITE_OK);
                sqlite3_close(seed);
                require(made == SQLITE_OK && defined, "Could not fill the SQLite extras fixture.");
                auto bytes = [](const std::filesystem::path& path) {
                    std::ifstream in(path, std::ios::binary);
                    return std::string(std::istreambuf_iterator<char>(in), {});
                };
                const auto extrasBefore = bytes(extrasFile);
                const SqliteWorkspace extras(extrasFile);
                auto column = [](const SqliteJson::Reading& reading, const char* label) {
                    const auto found = std::ranges::find_if(reading.columns, [&](const auto& c) { return c.label() == label; });
                    return found == reading.columns.end() ? SqliteJson::Column{} : *found;
                };

                // JSON: only orders.payload holds objects or arrays; plain.number holds numbers that are valid JSON but not structured.
                const auto json = extras.json("", "", 0, nullptr);
                std::vector<std::string> jsonColumns;
                for (const auto& c : json.columns) if (SqliteJson::isJson(c)) jsonColumns.push_back(c.label());
                const auto number = column(json, "plain.number"), payload = column(json, "orders.payload");
                require(json.available && jsonColumns == std::vector<std::string>{"orders.payload"} &&
                    number.sampled == 3 && number.valid == 3 && number.structured == 0 && payload.sampled == 3 && payload.valid == 3 && payload.structured == 3,
                    "SQLite JSON columns were found wrongly.");
                const auto value = extras.json("orders", "payload", 0, nullptr);
                auto node = [&](const SqliteJson::Reading& reading, const char* path) {
                    const auto found = std::ranges::find(reading.nodes, std::string(path), &SqliteJson::Node::path);
                    return found == reading.nodes.end() ? SqliteJson::Node{} : *found;
                };
                const auto sku = node(value, "$.items[0].sku");
                require(value.moreValues && !value.nodes.empty() && value.nodes[0].path == "$" && value.nodes[0].type == "object" &&
                    sku.atom == "A-1" && sku.type == "text" && sku.key == "sku" && node(value, "$.ship.express").type == "true" &&
                    node(value, "$.note").type == "null" && !value.truncated && value.valueBytes > 50,
                    "The SQLite JSON tree was wrong.");
                const auto expression = SqliteJson::extract("payload", sku.path);
                require(expression == "\"payload\" ->> '$.items[0].sku'" &&
                    extras.query("SELECT " + expression + " FROM orders WHERE id = 1", false, nullptr).rows.at(0).at(0) == "A-1",
                    "The copied ->> expression didn't read the node's value.");
                std::map<long long, const SqliteJson::Node*> byId;
                for (const auto& n : value.nodes) byId[n.id] = &n;
                const auto tree = SqliteJson::tree(value.nodes, 860);
                require(std::ranges::count(tree.marks, std::string("Dot"), &FigureMark::kind) == static_cast<long>(value.nodes.size()) &&
                    std::ranges::any_of(tree.marks, [](const auto& m) { return m.kind == "Dot" && m.key == "$.items[0].sku"; }) &&
                    SqliteJson::nodeLabel(node(value, "$.items[1]"), byId) == "[1]" && SqliteJson::nodeLabel(value.nodes[0], byId) == "$" &&
                    std::ranges::count(tree.marks, std::string("Line"), &FigureMark::kind) == 2 * (static_cast<long>(value.nodes.size()) - 1),
                    "The SQLite JSON tree figure was drawn wrongly.");
                const auto third = extras.json("orders", "payload", 2, nullptr);
                const auto jsonReport = SqliteJson::report(third);
                require(!third.moreValues && third.nodes.size() == 4 && third.nodes[0].type == "array" &&
                    jsonReport.sections.at(0).table.rows.size() == 4 && jsonReport.sections.at(1).table.rows.size() >= 2 && jsonReport.figure,
                    "The last SQLite JSON value or its report was wrong.");

                // R*Tree: definitions always; entries, overlap and coverage only when this build has the module.
                const auto parsed = SqliteRtree::parse("t", "rtree", "CREATE VIRTUAL TABLE t USING rtree(id, \"min x\", maxX, [min y], maxY, +label, +\"two words\")");
                require(parsed.id == "id" && parsed.problem.empty() &&
                    parsed.dimensions == std::vector<std::pair<std::string, std::string>>{{"min x", "maxX"}, {"min y", "maxY"}} &&
                    parsed.auxiliary == std::vector<std::string>{"label", "two words"} &&
                    !SqliteRtree::parse("u", "rtree", "CREATE VIRTUAL TABLE u USING rtree(id, a)").problem.empty(),
                    "R*Tree definitions were parsed wrongly.");
                const std::vector<SqliteRtree::Entry> sample{{1, {0, 0}, {10, 10}}, {2, {5, 5}, {15, 15}}, {3, {20, 0}, {30, 5}}};
                const auto [pairs, coverage, overlapped] = SqliteRtree::overlap(sample, 0, 1);
                const auto boxFigure = SqliteRtree::boxes(sample, parsed, 0, 1, 860, 320);
                require(pairs == 1 && std::fabs(coverage - 225.0 / 450) < .03 && std::fabs(overlapped - 25.0 / 225) < .03 &&
                    std::ranges::count(boxFigure.marks, std::string("accent"), &FigureMark::role) == 1 &&
                    std::ranges::count(boxFigure.marks, std::string("Line"), &FigureMark::kind) == 12,
                    "R*Tree overlap was measured wrongly.");
                // What a build without R*Tree or JSON shows, whichever build runs this.
                SqliteRtree::Reading withoutRtree;
                withoutRtree.tables.push_back(parsed);
                withoutRtree.chosen = parsed;
                const auto missing = SqliteRtree::report(withoutRtree);
                SqliteJson::Reading noJson;
                noJson.available = false;
                const auto withoutJson = SqliteJson::report(noJson);
                require(!missing.figure && missing.caption.find("no R*Tree module") != std::string::npos && missing.sections.at(1).table.rows.size() == 1 &&
                    withoutJson.caption.find("no JSON functions") != std::string::npos &&
                    std::ranges::any_of(withoutJson.facts, [](const auto& f) { return f.name == "JSON in this build" && f.value == "No"; }),
                    "A build without R*Tree or JSON didn't say so.");
                const auto rtree = extras.rtree("zones", 0, 1, nullptr);
                if (rtreeBuilt) {
                    std::vector<std::string> names;
                    for (const auto& t : rtree.tables) names.push_back(t.name);
                    const auto zones = std::ranges::find(rtree.tables, std::string("zones"), &SqliteRtree::Table::name);
                    const auto facts = SqliteRtree::report(rtree).facts;
                    require(rtree.compiled && names == std::vector<std::string>{"cubes", "spans", "zones"} && zones != rtree.tables.end() &&
                        zones->rows == 3 && zones->module == "rtree" && zones->auxiliary == std::vector<std::string>{"name"} &&
                        rtree.chosen && rtree.chosen->name == "zones" && rtree.entries.size() == 3 && rtree.entries[1].min == std::vector<double>{5, 5} &&
                        std::ranges::any_of(facts, [](const auto& f) { return f.name == "Overlapping pairs" && f.value == "1"; }),
                        "R*Tree entries were read wrongly.");
                    const auto cubes = extras.rtree("cubes", 0, 2, nullptr);
                    const auto spans = extras.rtree("spans", 0, 1, nullptr);
                    const auto spansReport = SqliteRtree::report(spans);
                    require(cubes.x == 0 && cubes.y == 2 && cubes.entries.size() == 1 && cubes.entries[0].id == 7 && extras.rtree("cubes", 1, 1, nullptr).y == 2 &&
                        spans.chosen && spans.chosen->module == "rtree_i32" && spans.chosen->dimensions.size() == 1 && spans.entries.size() == 3 &&
                        spansReport.figure && std::ranges::count(spansReport.figure->marks, std::string("accent"), &FigureMark::role) == 2,
                        "Other R*Tree dimensions or a one-dimensional table were drawn wrongly.");
                } else {
                    const auto report = SqliteRtree::report(rtree);
                    require(!rtree.compiled && rtree.tables.size() == 1 && rtree.tables[0].name == "zones" && rtree.tables[0].rows == -1 &&
                        rtree.entries.empty() && !report.figure && report.caption.find("no R*Tree module") != std::string::npos,
                        "A build without R*Tree didn't say so.");
                }

                // Table traits and index statistics.
                const auto traits = extras.traits(nullptr);
                auto table = [&](const SqliteTraits::Reading& reading, const char* name) {
                    const auto found = std::ranges::find(reading.tables, std::string(name), &SqliteTraits::TableTraits::name);
                    if (found == reading.tables.end()) throw std::runtime_error(std::string("SQLite table traits missed ") + name + ".");
                    return *found;
                };
                const auto orders = table(traits, "orders"), readings = table(traits, "readings"), plain = table(traits, "plain");
                const auto totalIndex = std::ranges::find(traits.indexes, std::string("orders_total"), &SqliteTraits::IndexStat::index);
                std::vector<std::string> readingBadges;
                for (const auto& b : SqliteTraits::badges(readings)) readingBadges.push_back(b.text);
                require(traits.tableList && traits.analyzed && orders.autoincrement && orders.sequence == 4 && !orders.strict && !orders.withoutRowid &&
                    orders.virtualColumns == std::vector<std::string>{"total_cents"} && orders.storedColumns == std::vector<std::string>{"label"} &&
                    readings.strict && readings.withoutRowid && !readings.autoincrement && table(traits, "kind\"s").strict &&
                    !plain.strict && !plain.withoutRowid && !plain.autoincrement && readingBadges == std::vector<std::string>{"STRICT", "WITHOUT ROWID"} &&
                    totalIndex != traits.indexes.end() && totalIndex->rows == 4 && totalIndex->columns == "total, customer" &&
                    totalIndex->perValue == std::vector<double>{1, 1} &&
                    std::ranges::any_of(traits.indexes, [](const auto& i) { return i.index == "orders_customer"; }) &&
                    std::ranges::any_of(traits.unanalyzed, [](const auto& u) { return u.index == "plain_word"; }),
                    "SQLite table traits were wrong.");
                if (rtreeBuilt)
                    require(table(traits, "zones").type == "virtual" && table(traits, "zones_node").type == "shadow", "Virtual and shadow tables weren't told apart.");
                SqliteTraits::IndexStat stat{"t", "i", "a", 1000, {250, 1}};
                auto oneColumn = stat, unique = stat;
                oneColumn.perValue = {5};
                unique.perValue = {1};
                require(SqliteTraits::parseStat("1000 250 1 unordered") == std::pair<long long, std::vector<double>>{1000, {250, 1}} &&
                    SqliteTraits::selectivity(stat).second.starts_with("Low") && SqliteTraits::selectivity(stat).second.ends_with("the full key finds one row") &&
                    SqliteTraits::selectivity(unique).second.starts_with("Unique") && SqliteTraits::selectivity(oneColumn).second == "High" &&
                    SqliteTraits::options("CREATE TABLE t (a) strict, without  rowid") == std::pair{true, true} &&
                    SqliteTraits::declaresAutoincrement("CREATE TABLE t (id INTEGER PRIMARY KEY AUTOINCREMENT)") &&
                    !SqliteTraits::declaresAutoincrement("CREATE TABLE \"autoincrement\" (a DEFAULT 'AUTOINCREMENT')"),
                    "SQLite index statistics or CREATE TABLE options were read wrongly.");
                const auto traitsReport = SqliteTraits::report(traits);
                require(std::ranges::any_of(traitsReport.figure->marks, [](const auto& m) { return m.kind == "Label" && m.text == "AUTOINCREMENT" && m.key == "orders"; }) &&
                    traitsReport.sections.at(0).table.rows.size() == traits.indexes.size() + traits.unanalyzed.size(),
                    "The SQLite table traits report was wrong.");
                const auto unanalysed = sqlite.traits(nullptr);
                const auto unanalysedFacts = SqliteTraits::report(unanalysed).facts;
                require(!unanalysed.analyzed && unanalysed.indexes.empty() && !unanalysed.unanalyzed.empty() &&
                    std::ranges::any_of(unanalysedFacts, [](const auto& f) { return f.value == "ANALYZE hasn't run on this file"; }) &&
                    table(unanalysed, "shipping lanes").withoutRowid && table(unanalysed, "ship\"ments").storedColumns == std::vector<std::string>{"copy"},
                    "A file without ANALYZE didn't say so.");

                // Triggers and views.
                const auto logic = extras.triggersAndViews(nullptr);
                auto trigger = [&](const char* name) {
                    const auto found = std::ranges::find(logic.triggers, std::string(name), &SqliteTriggers::Trigger::name);
                    if (found == logic.triggers.end()) throw std::runtime_error(std::string("SQLite triggers missed ") + name + ".");
                    return *found;
                };
                const auto audit = trigger("orders_audit"), keep = trigger("keep readings"), instead = trigger("big_orders_insert"), touch = trigger("orders_touch");
                require(logic.triggers.size() == 4 &&
                    audit.timing == "AFTER" && audit.event == "INSERT" && audit.table == "orders" && audit.forEachRow && audit.when == "NEW.total > 100" &&
                    audit.writes == std::vector<std::string>{"plain"} && audit.body.starts_with("INSERT INTO plain") &&
                    keep.timing == "BEFORE" && keep.event == "DELETE" && keep.table == "readings" && !keep.forEachRow && keep.writes.empty() &&
                    instead.timing == "INSTEAD OF" && instead.event == "INSERT" && instead.table == "big_orders" &&
                    instead.writes == std::vector<std::string>{"orders", "plain"} && instead.body.ends_with("WHERE id = 1;") &&
                    touch.timing == "AFTER" && touch.event == "UPDATE" && touch.columns == "total, customer" && touch.writes == std::vector<std::string>{"plain"},
                    "SQLite triggers were read wrongly.");
                auto view = [&](const char* name) {
                    const auto found = std::ranges::find(logic.views, std::string(name), &SqliteTriggers::View::name);
                    if (found == logic.views.end()) throw std::runtime_error(std::string("SQLite views missed ") + name + ".");
                    return *found;
                };
                const auto bigOrders = view("big_orders");
                auto bigNames = view("big_names");
                std::ranges::sort(bigNames.reads);
                require(bigOrders.reads == std::vector<std::string>{"orders"} && bigOrders.through.empty() && bigOrders.problem.empty() &&
                    bigOrders.select.starts_with("SELECT id, customer FROM orders") &&
                    bigNames.reads == std::vector<std::string>{"orders", "plain"} && bigNames.through == std::vector<std::string>{"big_orders"},
                    "SQLite view reads were wrong.");
                const auto logicReport = SqliteTriggers::report(logic);
                const auto plainLogic = sqlite.triggersAndViews(nullptr);
                require(std::ranges::count(logicReport.figure->marks, std::string("Dot"), &FigureMark::kind) >= 8 &&
                    logicReport.sections.at(0).table.rows.size() == 4 && logicReport.sections.at(1).table.rows.size() == 2 &&
                    plainLogic.triggers.empty() && plainLogic.views.size() == 1 && plainLogic.views[0].name == "outbound",
                    "The SQLite triggers and views report was wrong.");
                require(bytes(extrasFile) == extrasBefore, "Reading JSON, R*Tree, traits, triggers or views changed the SQLite file.");
                std::cout << (rtreeBuilt ? "This SQLite build has R*Tree; entries were read and drawn.\n"
                    : "This SQLite build has no R*Tree; the definitions-only path was checked.\n");
            }

            // Recent files: newest first, one per path, at most twelve; a drop opens the first dropped file.
            {
                const auto now = g_get_real_time();
                constexpr gint64 hour = 3600LL * G_USEC_PER_SEC;
                auto recent = SqliteRecent::add({}, "/data/a.db", 10, now - 3 * hour);
                recent = SqliteRecent::add(recent, "/data/b.db", 2048, now - 2 * hour);
                recent = SqliteRecent::add(recent, "/data/a.db", 4096, now);
                for (int i = 0; i < 20; ++i) recent = SqliteRecent::add(recent, "/old/" + std::to_string(i) + ".db", i, now - (240 + i * 24) * hour);
                std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> local(g_date_time_new_from_unix_local(now / G_USEC_PER_SEC), g_date_time_unref);
                std::unique_ptr<char, decltype(&g_free)> clock(g_date_time_format(local.get(), "%H:%M"), g_free);
                require(recent.size() == SqliteRecent::kept && recent[0].path == "/data/a.db" && recent[0].bytes == 4096 && recent[1].path == "/data/b.db" &&
                    std::ranges::count(recent, std::string("/data/a.db"), &SqliteRecent::RecentFile::path) == 1 &&
                    SqliteRecent::fromJson(SqliteRecent::toJson(recent)) == recent && SqliteRecent::toJson(recent).find("\"opened\"") != std::string::npos &&
                    SqliteRecent::label(recent[0], now) == std::string("a.db · 4.0 KB · today ") + clock.get() &&
                    SqliteRecent::label(recent[1], now, "Bees").starts_with("Bees (b.db) · 2.0 KB") &&
                    SqliteRecent::dropped({"/nowhere/missing.db", file}) == file && SqliteRecent::dropped({"/nowhere/missing.db"}).empty(),
                    "SQLite recent files were kept wrongly.");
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
            // The drawn plan: a rowid read is a lookup; a filter on an unindexed column scans the table and sorts.
            const auto lookupSteps = PlanSteps::sqlite(sqlite.query("SELECT * FROM outbound WHERE id = 9", true, nullptr));
            const auto scanSteps = PlanSteps::sqlite(sqlite.query("SELECT id FROM \"ship\"\"ments\" WHERE packet IS NULL ORDER BY copy", true, nullptr));
            require(lookupSteps.size() == 1 && lookupSteps[0].label == "Index lookup" &&
                std::ranges::any_of(scanSteps, [](const auto& step) { return step.label == "Full table scan" && step.fullScan; }) &&
                std::ranges::any_of(scanSteps, [](const auto& step) { return step.label == "Sort with a temporary b-tree"; }),
                "SQLite plan steps were wrong.");
            for (const auto text : {"DELETE FROM \"ship\"\"ments\"", "ATTACH ':memory:' AS other", "SELECT load_extension('disabled')",
                "PRAGMA query_only=OFF", "PRAGMA main.integrity_check", "SELECT 1; SELECT 2"}) {
                try { sqlite.query(text, false, nullptr); }
                catch (const std::invalid_argument&) { continue; }
                throw std::runtime_error("SQLite accepted a blocked statement.");
            }
            checkSqliteEdits();
            std::cout << "SQLite file discovery, metadata, typed previews, paging, query plans, read-only checks and reviewed row edits passed.\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
}
