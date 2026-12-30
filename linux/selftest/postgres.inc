// `dbcowboy --check`. Included inside main.cpp's anonymous namespace.
int runPostgresCheck() {
        try {
            checkWorkspace();
            checkEngineConnections();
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
                // pgvector 1.0 reports -1 for ivfflat.probes: it picks the number from the index.
                for (const std::string_view name : {"hnsw.ef_search", "ivfflat.probes"})
                    if (!std::ranges::any_of(settings.rows, [name](const auto& row) {
                        return row[0] == name && std::stoi(row[1]) != 0;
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
