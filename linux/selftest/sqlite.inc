// `dbcowboy --check-sqlite`. Included inside main.cpp's anonymous namespace.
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
            std::cout << "SQLite file discovery, metadata, typed previews, paging, query plans and read-only checks passed.\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
}
