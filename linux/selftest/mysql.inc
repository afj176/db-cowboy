// `dbcowboy --check-mysql`. Included inside main.cpp's anonymous namespace.
int runMySqlCheck() {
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
            // The drawn plan: a primary-key read is a lookup; a filter on an unindexed column scans the whole table.
            const auto lookupSteps = PlanSteps::mySql(plan.rows[0][0]);
            const auto scanSteps = PlanSteps::mySql(mysql.query("SELECT id FROM shipments WHERE note_copy = 'Shipment 2 copy'", true, nullptr).rows[0][0]);
            require(!lookupSteps.empty() && lookupSteps.front().label.starts_with("Query block") &&
                std::ranges::none_of(lookupSteps, &PlanStep::fullScan) &&
                std::ranges::any_of(scanSteps, [](const auto& step) { return step.fullScan && step.detail.starts_with("shipments"); }),
                "MySQL or MariaDB plan steps were wrong.");
            const auto joined = PlanSteps::mySql(R"({"query_block":{"select_id":1,"nested_loop":[{"table":{"table_name":"a","access_type":"ALL","rows":12}},{"table":{"table_name":"b","access_type":"eq_ref","key":"PRIMARY","rows":1}}]}})");
            require(joined.size() == 4 && joined[1].label == "Nested loop join" && joined[2].fullScan && joined[2].rows == 12.0 &&
                joined[3].label == "Index lookup" && joined[3].detail == "b · key PRIMARY" && joined[3].depth == 2 &&
                PlanSteps::summary(joined).front() == "Full scans: a.", "A recorded MySQL join plan was not read as steps.");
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
                // Health with statement and index statistics: the digest reader may read them, though not InnoDB status.
                const auto healthy = MySqlWorkspace(digestAddress).health(nullptr);
                const auto healthReport = MySqlHealth::report(healthy);
                require(healthy.performanceSchema && healthy.digests && !healthy.digests->empty() &&
                    std::ranges::any_of(*healthy.digests, [](const auto& digest) { return digest.text.find("shipments") != std::string::npos; }) &&
                    std::ranges::none_of(*healthy.digests, [](const auto& digest) { return digest.text.find("outside_digest_probe") != std::string::npos; }) &&
                    healthy.unused && healthy.tableIo && healthy.lockWaits && healthy.innodbNote.find("PROCESS") != std::string::npos &&
                    healthReport.figure && healthReport.sections.at(0).table.rows.size() == healthy.digests->size(),
                    "MySQL health with statement statistics failed.");
            } else if (g_strcmp0(g_getenv("DBCOWBOY_TEST_MYSQL_DIGEST_DISABLED"), "1") == 0) {
                requireDigestError("Performance Schema is disabled");
            }
            // Health: redundant indexes come from information_schema, so every account sees them; statement statistics
            // need performance_schema (off on MariaDB by default) and a grant this account lacks.
            const auto health = mysql.health(nullptr);
            const auto covered = MySqlHealth::redundant(health.indexes.value_or(std::vector<MySqlHealth::IndexColumn>{}));
            const bool disabled = g_strcmp0(g_getenv("DBCOWBOY_TEST_MYSQL_DIGEST_DISABLED"), "1") == 0;
            require(std::ranges::any_of(covered, [](const auto& item) { return item.table == "lanes" && item.redundant == "lanes_zone" && item.covering.starts_with("PRIMARY"); }) &&
                !health.digests && !health.digestNote.empty() && health.status.contains("select_scan") &&
                (disabled ? !health.performanceSchema && health.digestNote.find("performance_schema is off") != std::string::npos
                          : health.performanceSchema && health.digestNote.find("can't read") != std::string::npos) &&
                MySqlHealth::report(health).sections.size() == 7, "MySQL health notes or redundant indexes were wrong.");
            // Redundant indexes: a leading prefix is covered; uniqueness is kept; of two identical indexes the later name goes.
            auto indexColumn = [](const char* index, bool unique, int position, const char* name) { return MySqlHealth::IndexColumn{"s", "t", index, unique, position, name, 0, "BTREE"}; };
            const auto rules = MySqlHealth::redundant({indexColumn("PRIMARY", true, 1, "a"), indexColumn("PRIMARY", true, 2, "b"), indexColumn("by_a", false, 1, "a"),
                indexColumn("unique_a", true, 1, "a"), indexColumn("by_b", false, 1, "b"), indexColumn("copy_b", false, 1, "b"), indexColumn("by_ba", false, 1, "b"), indexColumn("by_ba", false, 2, "a")});
            std::vector<std::string> ruled;
            for (const auto& item : rules) ruled.push_back(item.redundant + ">" + item.covering);
            std::ranges::sort(ruled);
            require(ruled == std::vector<std::string>{"by_a>PRIMARY (a, b)", "by_b>by_ba (b, a)", "copy_b>by_ba (b, a)"}, "Redundant index rules were wrong.");
            require(MySqlHealth::latestDeadlock("x\n------------------------\nLATEST DETECTED DEADLOCK\n------------------------\n2026-11-30 10:00:00 0x1\n*** (1) TRANSACTION:\n------------\nTRANSACTIONS\n") ==
                "2026-11-30 10:00:00 0x1\n*** (1) TRANSACTION:" && MySqlHealth::latestDeadlock("no deadlock here").empty(), "The latest deadlock was not cut from InnoDB status.");
            // Plugins: every server lists InnoDB and an active authentication plugin; MariaDB also lists plugins it could
            // install, and MySQL components need a grant this account lacks.
            const auto plugins = mysql.plugins(nullptr);
            const bool maria = g_strcmp0(g_getenv("DBCOWBOY_TEST_MYSQL_DIGEST_DISABLED"), "1") == 0;
            const auto pluginReport = MySqlPlugins::report(plugins);
            require(plugins.mariaDb == maria && plugins.listsAvailable == maria &&
                std::ranges::any_of(plugins.plugins, [](const auto& p) { return p.name == "InnoDB" && p.type == "STORAGE ENGINE" && p.status == "ACTIVE"; }) &&
                std::ranges::any_of(plugins.plugins, [](const auto& p) { return p.type == "AUTHENTICATION" && p.status == "ACTIVE"; }) &&
                (!maria || std::ranges::any_of(plugins.plugins, [](const auto& p) { return p.status == "NOT INSTALLED" && !p.library.empty(); })) &&
                plugins.engines && std::ranges::any_of(plugins.engines->rows, [](const auto& row) { return row[0] == "InnoDB" && row[1] == "DEFAULT"; }) &&
                (maria || (!plugins.components && plugins.componentNote.find("mysql.component") != std::string::npos)) && pluginReport.figure &&
                std::ranges::any_of(pluginReport.sections, [](const auto& s) { return s.title == "Available"; }) == maria,
                "MySQL or MariaDB plugins were read wrongly.");
            // Server status: the version and connections, and at least this account's own running statement.
            auto hasFact = [](const ServerOverview& overview, const char* name) { return std::ranges::any_of(overview.facts, [&](const auto& fact) { return fact.name == name && !fact.value.empty(); }); };
            const auto status = mysql.serverStatus(nullptr);
            require(hasFact(status, "Version") && hasFact(status, "Connections") && !status.activity.rows.empty() &&
                std::ranges::find(status.activity.columns, "Statement") != status.activity.columns.end(), "MySQL or MariaDB server status failed.");
            // Search: the cowboy_search database (mysql-search.sql) has a FULLTEXT index; MariaDB 11.7+ also has vector tables
            // (mariadb-vectors.sql), and anything older says what vectors need.
            {
                std::string searchAddress = address;
                const auto slash = searchAddress.rfind("/cowboy_fixture");
                require(slash != std::string::npos, "The MySQL fixture URI doesn't name cowboy_fixture.");
                searchAddress.replace(slash, std::string("/cowboy_fixture").size(), "/cowboy_search");
                const MySqlWorkspace searching(searchAddress);
                const auto targets = searching.searchTargets(nullptr);
                auto labels = [](const SearchHits::Search& search) {
                    std::vector<std::string> names;
                    for (const auto& hit : search.hits) names.push_back(hit.label);
                    return names;
                };
                require(targets.fullTexts.size() == 1 && targets.fullTexts[0].table == "notes" && targets.fullTexts[0].index == "notes_text" &&
                    targets.fullTexts[0].columns == std::vector<std::string>{"title", "body"} && targets.keys.contains("notes") &&
                    targets.keys.at("notes") == std::vector<std::string>{"id"}, "FULLTEXT indexes were read wrongly.");
                const auto words = searching.searchFullText(targets.fullTexts[0], targets.keys.at("notes"), "parcel shipment", 10, nullptr);
                const auto must = searching.searchFullText(targets.fullTexts[0], targets.keys.at("notes"), "+customs -harbour", 10, nullptr);
                require(words.kind == "Text" && words.measure == "relevance" && words.hits.size() == 3 && words.hits[0].label == "4" &&
                    std::ranges::all_of(words.hits, [](const auto& h) { return h.score > 0; }) &&
                    words.hits[0].score >= words.hits[1].score && words.hits[1].score >= words.hits[2].score &&
                    std::ranges::any_of(words.hits[0].fields, [](const auto& f) { return f.first == "title" && f.second == "Customs"; }) &&
                    labels(must) == std::vector<std::string>{"4"} && MySqlSearch::mode("+a -b") == "IN BOOLEAN MODE" &&
                    MySqlSearch::mode("plain words") == "IN NATURAL LANGUAGE MODE", "Full-text search was wrong.");
                if (targets.vectorNote.empty()) {
                    require(targets.vectors.size() == 2 && targets.vectors[0].table == "cargo" && targets.vectors[0].column == "embedding" &&
                        targets.vectors[0].dimensions == 3 && targets.vectors[0].index == "cargo_embedding" && targets.vectors[0].distance == "cosine" &&
                        targets.vectors[1].table == "loose" && targets.vectors[1].dimensions == 2 && targets.vectors[1].index.empty(),
                        "Vector columns were read wrongly.");
                    const auto near = searching.searchVector(targets, targets.vectors[0], "[0, 1, 0]", 3, nullptr);
                    const auto loose = searching.searchVector(targets, targets.vectors[1], "[1, 0.1]", 5, nullptr);
                    const auto searchReport = MySqlSearch::report(targets, &near, "");
                    require(near.kind == "Vector" && near.measure == "cosine distance" && near.lowerIsCloser &&
                        labels(near) == std::vector<std::string>{"east", "northeast", "north"} && std::abs(near.hits[0].score) < 1e-6 &&
                        std::ranges::all_of(near.hits, [](const auto& h) {
                            return std::ranges::any_of(h.fields, [](const auto& f) { return f.first == "title"; }) &&
                                std::ranges::none_of(h.fields, [](const auto& f) { return f.first == "embedding"; });
                        }) &&
                        labels(loose) == std::vector<std::string>{"1", "2"} && searchReport.sections.at(0).table.rows.size() == 3 &&
                        searchReport.sections.at(2).table.rows.size() == 2, "Vector search was wrong.");
                    try { (void)searching.searchVector(targets, targets.vectors[0], "[1, 0]", 3, nullptr); throw std::logic_error("A 2-number vector searched a 3-dimensional column."); }
                    catch (const std::invalid_argument& error) { require(std::string_view(error.what()).find("3 numbers") != std::string_view::npos, "The column's dimensions weren't explained."); }
                } else require(targets.vectors.empty() && targets.vectorNote.find(expected == "MariaDB" ? "MariaDB 11.7" : "MySQL") != std::string::npos,
                    "A server without vectors was reported wrongly.");
                require(MySqlSearch::dimensions("vector(768)") == 768 && MySqlSearch::indexDistance("  VECTOR KEY `v` (`e`) `DISTANCE`='cosine'", "v") == "cosine" &&
                    MySqlSearch::indexDistance("  VECTOR KEY `v` (`e`) `M`=8", "v") == "euclidean" && MySqlSearch::vectorSupport("11.8.2-MariaDB", true).empty() &&
                    MySqlSearch::vectorSupport("11.4.5-MariaDB", true).find("11.7") != std::string::npos &&
                    MySqlSearch::vectorSupport("9.1.0", false).find("HeatWave") != std::string::npos, "MySQL vector metadata was read wrongly.");
            }
            std::cout << expected << " schema browsing, paging, generated columns, read-only SQL, query plans, server status, health, plugins and search passed.\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
}
