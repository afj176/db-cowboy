// `dbcowboy --check-mysql`. Included inside main.cpp's anonymous namespace.
// Reviewed row edits on MySQL and MariaDB (README, MySQL and MariaDB row edits), against .github/fixtures/mysql-edits.sql:
// database cowboy_edits, written by cowboy_writer and read by cowboy_reader. Part of `dbcowboy --check-mysql` when
// DBCOWBOY_TEST_EDITS=1. The rows it touches are reset through the writer first, so it can run again on the same server.
std::string checkMySqlEdits(const std::string& readerAddress) {
    using EngineChanges::Cell;
    using EngineChanges::Change;
    using EngineChanges::Kind;
    auto require = [](bool value, const std::string& error) { if (!value) throw std::runtime_error("MySQL row edits: " + error); };
    // The writer and the reader on cowboy_edits, from the reader's fixture address.
    const auto address = [&](const char* user, const char* password) {
        std::unique_ptr<GUri, decltype(&g_uri_unref)> parsed(g_uri_parse(readerAddress.c_str(), G_URI_FLAGS_HAS_PASSWORD, nullptr), g_uri_unref);
        require(parsed != nullptr, "the fixture address could not be read.");
        std::unique_ptr<char, decltype(&g_free)> joined(g_uri_join_with_user(G_URI_FLAGS_HAS_PASSWORD, g_uri_get_scheme(parsed.get()),
            user ? user : g_uri_get_user(parsed.get()), password ? password : g_uri_get_password(parsed.get()), nullptr,
            g_uri_get_host(parsed.get()), g_uri_get_port(parsed.get()), "/cowboy_edits", g_uri_get_query(parsed.get()), nullptr), g_free);
        return std::string(joined.get());
    };
    const auto writerAddress = address("cowboy_writer", "cowboy-mysql-writer");
    const MySqlWorkspace writer(writerAddress), reader(address(nullptr, nullptr));
    // A plain client connection as the writer, as another program would have: resets the rows and changes them behind
    // the staged batch.
    std::unique_ptr<GUri, decltype(&g_uri_unref)> target(g_uri_parse(writerAddress.c_str(), G_URI_FLAGS_HAS_PASSWORD, nullptr), g_uri_unref);
    std::unique_ptr<MYSQL, decltype(&mysql_close)> plain(mysql_init(nullptr), mysql_close);
    const unsigned protocol = MYSQL_PROTOCOL_TCP, disabled = SSL_MODE_DISABLED;
    mysql_options(plain.get(), MYSQL_OPT_PROTOCOL, &protocol);
    mysql_options(plain.get(), MYSQL_OPT_SSL_MODE, &disabled);
    const bool publicKey = true;
    mysql_options(plain.get(), MYSQL_OPT_GET_SERVER_PUBLIC_KEY, &publicKey);
    mysql_options(plain.get(), MYSQL_SET_CHARSET_NAME, "utf8mb4");
    require(mysql_real_connect(plain.get(), g_uri_get_host(target.get()), "cowboy_writer", "cowboy-mysql-writer", "cowboy_edits",
        static_cast<unsigned>(g_uri_get_port(target.get())), nullptr, 0) != nullptr, std::string("the writer could not connect: ") + mysql_error(plain.get()));
    const auto run = [&](const std::string& sql) {
        if (mysql_real_query(plain.get(), sql.data(), sql.size()) != 0)
            throw std::runtime_error("MySQL row edits fixture: " + std::string(mysql_error(plain.get())) + " in " + sql);
    };
    const auto value = [&](const std::string& sql) {
        run(sql);
        std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)> result(mysql_store_result(plain.get()), mysql_free_result);
        auto row = result ? mysql_fetch_row(result.get()) : nullptr;
        if (!row) return std::string("none");
        const auto lengths = mysql_fetch_lengths(result.get());
        return row[0] ? std::string(row[0], lengths[0]) : std::string("NULL");
    };
    for (const auto* statement : {
            "DELETE FROM parcels",
            "INSERT INTO parcels (id,label,weight,price,shipped_at,meta,tag,note) VALUES "
            "(1,'Saddle',2.5,19.99,'2024-03-01 10:15:30.125','{\"color\": \"brown\", \"sizes\": [1, 2]}',X'00FF10',NULL),"
            "(2,'Lasso',0.1,5.00,'2024-03-02 08:00:00.000','{\"length\": 12}',X'CAFE','coiled'),(3,'Spurs',NULL,NULL,NULL,NULL,NULL,DEFAULT)",
            "DELETE FROM routes", "INSERT INTO routes VALUES (1,1,'North'),(1,2,'North east'),(2,1,'South')",
            "DELETE FROM badges", "INSERT INTO badges VALUES ('B-1','Ada'),('B-2',NULL)",
            "DELETE FROM loose_notes", "INSERT INTO loose_notes VALUES ('first'),('second')"})
        run(statement);

    // What can be staged, and why not.
    const auto parcels = writer.describe("parcels", nullptr), routes = writer.describe("routes", nullptr);
    const auto badges = writer.describe("badges", nullptr), loose = writer.describe("loose_notes", nullptr);
    const auto archive = writer.describe("archive_log", nullptr), labels = writer.describe("parcel_labels", nullptr);
    require(parcels.keyed() && parcels.key == std::vector<std::string>{"id"} && parcels.keyDescription == "PRIMARY KEY (id)" &&
        parcels.column("id")->autoIncrement && parcels.column("tag")->binary && parcels.column("label_upper")->generated &&
        parcels.column("label_length")->generated && !parcels.column("label")->nullable && parcels.column("note")->hasDefault,
        "parcels was described wrongly.");
    const auto assignable = parcels.assignable(Kind::insert);
    require(assignable.size() == 8 && std::ranges::none_of(assignable, &EngineChanges::Column::generated) && parcels.assignable(Kind::update).size() == 7,
        "generated or key columns were offered for assignment.");
    require(routes.keyed() && routes.key == std::vector<std::string>{"zone", "code"}, "the composite key was missed.");
    require(badges.keyed() && badges.key == std::vector<std::string>{"code"} && badges.keyDescription == "UNIQUE NOT NULL key badge_code (code)",
        "the UNIQUE NOT NULL key wasn't used without a primary key.");
    require(loose.insertable() && !loose.keyed() && loose.noKey.find("PRIMARY KEY") != std::string::npos, "a table without a key wasn't limited to inserts.");
    require(!archive.insertable() && archive.readOnly.find("MyISAM") != std::string::npos, "the MyISAM table wasn't refused: " + archive.readOnly);
    require(labels.readOnly == EngineChanges::viewReason(), "the view wasn't refused.");

    // Browsed rows carry their key; staging re-reads the row in the exact form.
    const auto relation = [](const char* name) { return MySqlWorkspace::Relation{name, "BASE TABLE", "InnoDB"}; };
    const auto parcelRows = reader.browse(relation("parcels"), 0, nullptr), routeRows = reader.browse(relation("routes"), 0, nullptr);
    require(parcelRows.columns.size() == 10 && parcelRows.snapshots.size() == 3 && Cell::decode(parcelRows.snapshots[0]) == std::vector{Cell::text("1")} &&
        routeRows.snapshots.size() == 3 && Cell::decode(routeRows.snapshots[1]) == std::vector{Cell::text("1"), Cell::text("2")},
        "browsed rows didn't carry their keys.");
    require(reader.browse(relation("loose_notes"), 0, nullptr).snapshots.empty(), "rows without a key carried one.");
    auto saddle = reader.capture("parcels", Kind::update, {Cell::text("1")}, nullptr);
    auto lasso = reader.capture("parcels", Kind::update, {Cell::text("2")}, nullptr);
    require(*saddle.originalValue("weight") == Cell::text("2.5") && *saddle.originalValue("tag") == Cell::text("00FF10") &&
        *saddle.originalValue("shipped_at") == Cell::text("2024-03-01 10:15:30.125") && saddle.originalValue("note")->type == Cell::Type::null &&
        saddle.originalValue("meta")->bytes.find("brown") != std::string::npos, "the original row wasn't captured in the exact form.");

    // A batch across tables: inserts, updates and deletes in one transaction, then read back.
    saddle.values = {{"note", "oiled"}};
    lasso.values = {{"weight", "0.2"}, {"tag", "beef01"}};
    Change rope{Kind::insert, "parcels", {{"label", "Rope"}, {"weight", "1.25"}, {"price", "3.50"}, {"meta", R"({"k": 1})"}, {"tag", "BEEF"}}, {}, {}};
    auto northEast = writer.capture("routes", Kind::remove, {Cell::text("1"), Cell::text("2")}, nullptr);
    auto south = writer.capture("routes", Kind::update, {Cell::text("2"), Cell::text("1")}, nullptr);
    south.values = {{"name", "Southbound"}};
    auto grace = writer.capture("badges", Kind::update, {Cell::text("B-2")}, nullptr);
    grace.values = {{"holder", "Grace"}};
    Change looseInsert{Kind::insert, "loose_notes", {{"body", "third"}}, {}, {}};
    const auto preview = writer.statements(parcels, saddle);
    std::string expectedSql = "UPDATE `cowboy_edits`.`parcels` SET `note` = ? WHERE `id` = ?";
    for (const char* name : {"label", "weight", "price", "shipped_at", "meta", "tag", "note", "label_upper", "label_length"})
        expectedSql += std::string(" AND ") + (std::string_view(name) == "tag" ? "HEX(`tag`)" :
            "CAST(`" + std::string(name) + "` AS CHAR CHARACTER SET utf8mb4) COLLATE utf8mb4_bin") + " <=> ?";
    require(preview.size() == 1 && preview[0].sql == expectedSql &&
        preview[0].parameters.size() == 11 && preview[0].parameters[0] == "'oiled'" && preview[0].parameters[1] == "'1'" &&
        preview[0].parameters[7] == "'00FF10'" && preview[0].parameters[8] == "NULL",
        "the reviewed statement or its parameters were wrong: " + (preview.empty() ? std::string() : preview[0].text()));
    writer.apply({rope, saddle, lasso, northEast, south, grace, looseInsert}, nullptr);
    require(value("SELECT CONCAT_WS('|', label_upper, note, HEX(tag), CAST(weight AS CHAR), price) FROM parcels WHERE label = 'Rope'") == "ROPE|none|BEEF|1.25|3.50" &&
        value("SELECT note FROM parcels WHERE id = 1") == "oiled" && value("SELECT CONCAT(CAST(weight AS CHAR), '|', HEX(tag)) FROM parcels WHERE id = 2") == "0.2|BEEF01" &&
        value("SELECT COUNT(*) FROM routes") == "2" && value("SELECT name FROM routes WHERE zone = 2 AND code = 1") == "Southbound" &&
        value("SELECT holder FROM badges WHERE code = 'B-2'") == "Grace" && value("SELECT COUNT(*) FROM loose_notes") == "3",
        "the applied batch didn't read back.");

    // Setting a value it already has still matches its one row (found rows, not changed rows).
    auto spurs = writer.capture("parcels", Kind::update, {Cell::text("3")}, nullptr);
    spurs.values = {{"label", "Spurs"}};
    writer.apply({spurs}, nullptr);

    // A row changed by another session between staging and apply: the whole batch rolls back.
    auto north = writer.capture("routes", Kind::remove, {Cell::text("1"), Cell::text("1")}, nullptr);
    auto again = writer.capture("parcels", Kind::update, {Cell::text("1")}, nullptr);
    again.values = {{"note", "conflict"}};
    run("UPDATE parcels SET note = 'changed elsewhere' WHERE id = 1");
    std::string conflict;
    try { writer.apply({north, again}, nullptr); }
    catch (const std::runtime_error& error) { conflict = error.what(); }
    require(conflict.find("a row may have changed; the entire batch was rolled back") != std::string::npos, "a conflicting batch wasn't refused: " + conflict);
    require(value("SELECT COUNT(*) FROM routes WHERE zone = 1 AND code = 1") == "1" && value("SELECT note FROM parcels WHERE id = 1") == "changed elsewhere",
        "a rolled-back batch left a change behind.");

    // The reader can stage, but its apply is refused for permission, and nothing is written.
    std::string permission;
    try { reader.apply({Change{Kind::insert, "parcels", {{"label", "Reader"}}, {}, {}}}, nullptr); }
    catch (const std::runtime_error& error) { permission = error.what(); }
    require(permission.find("can't write to the table") != std::string::npos && value("SELECT COUNT(*) FROM parcels WHERE label = 'Reader'") == "0",
        "a reader's apply wasn't refused for permission: " + permission);

    // Refusals: a generated column, a view, a MyISAM table, an update without a key, a bad hex value.
    const auto refused = [&](const std::function<void()>& attempt, const char* expected) {
        try { attempt(); }
        catch (const std::runtime_error& error) { return std::string_view(error.what()).find(expected) != std::string_view::npos; }
        return false;
    };
    require(refused([&] { writer.statements(parcels, Change{Kind::insert, "parcels", {{"label", "X"}, {"label_upper", "X"}}, {}, {}}); }, "generated column") &&
        refused([&] { writer.apply({Change{Kind::insert, "parcels", {{"label", "X"}, {"label_length", "1"}}, {}, {}}}, nullptr); }, "generated column") &&
        refused([&] { writer.apply({Change{Kind::insert, "parcel_labels", {{"label", "X"}}, {}, {}}}, nullptr); }, "Views are read-only") &&
        refused([&] { writer.apply({Change{Kind::insert, "archive_log", {{"id", "2"}}, {}, {}}}, nullptr); }, "MyISAM") &&
        refused([&] { writer.capture("loose_notes", Kind::update, {Cell::text("first")}, nullptr); }, "PRIMARY KEY") &&
        refused([&] { writer.statements(parcels, Change{Kind::insert, "parcels", {{"label", "X"}, {"tag", "not hex"}}, {}, {}}); }, "hex digits"),
        "a refused change was accepted.");
    require(value("SELECT COUNT(*) FROM parcels WHERE label = 'X'") == "0" && value("SELECT COUNT(*) FROM archive_log") == "1",
        "a refused change was written.");
    return ", reviewed row edits";
}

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
                std::ranges::find(status.activity.columns, "Statement") != status.activity.columns.end() &&
                std::ranges::none_of(status.activity.rows, [](const auto& row) { return row[4] == "Sleep" || row[4] == "Daemon"; }) &&
                status.note.find("Activity lists every connection") != std::string::npos, "MySQL or MariaDB server status failed.");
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
            // Extras (README, MySQL and MariaDB extras) that need no server: histogram formats, replication column names,
            // routine signatures, event schedules and the time travel slider.
            {
                const auto binary = MySqlExtras::parseMariaDb("t", "c", "SINGLE_PREC_HB", "4080C0", "0", "100", 0, "");
                const auto doubled = MySqlExtras::parseMariaDb("t", "c", "DOUBLE_PREC_HB", "FF7F", "a", "z", .5, "");
                require(binary.buckets.size() == 4 && binary.buckets[0].from == "0" && binary.buckets[0].share == .25 && binary.buckets[0].to.starts_with("25.09") &&
                    binary.buckets[3].to == "100" && doubled.buckets.size() == 2 && doubled.buckets[0].share == .25 && doubled.buckets[0].to.ends_with("of the range"),
                    "MariaDB binary histograms were read wrongly.");
                const auto histogram = MySqlExtras::parseMySql("t", "c", R"({"buckets": [[1, 4, 0.25, 4], [5, 9, 0.75, 5], [10, 12, 0.9, 3]], "null-values": 0.1, "last-updated": "2026-01-02 03:04:05.000000", "sampling-rate": 0.5, "histogram-type": "equi-height", "number-of-buckets-specified": 4, "data-type": "int"})");
                const auto singleton = MySqlExtras::parseMySql("t", "c", R"({"buckets": [["base64:type254:ZWFzdA==", 0.5], ["base64:type254:d2VzdA==", 1.0]], "histogram-type": "singleton"})");
                require(histogram.type == "equi-height" && histogram.sampling == "50% of rows" && histogram.requested == 4 && histogram.nulls == .1 &&
                    histogram.buckets.size() == 3 && std::abs(histogram.buckets[1].share - .5) < 1e-9 && histogram.buckets[2].from == "10" &&
                    histogram.buckets[2].to == "12" && histogram.buckets[2].distinct == 3 && singleton.buckets.size() == 2 && singleton.buckets[0].from == "east" &&
                    singleton.buckets[1].to == "west" &&
                    MySqlExtras::createHistogram(false, "a`b", "c") == "ANALYZE TABLE `a``b` UPDATE HISTOGRAM ON `c` WITH 32 BUCKETS;" &&
                    MySqlExtras::createHistogram(true, "t", "c") == "ANALYZE TABLE `t` PERSISTENT FOR COLUMNS (`c`) INDEXES ();" &&
                    !MySqlExtras::histogrammable(false, "json") && MySqlExtras::histogrammable(true, "longtext") &&
                    std::ranges::count(MySqlExtras::histogramColumns(histogram.buckets, 100).marks, std::string("Rect"), &FigureMark::kind) == 3,
                    "MySQL histograms were read or drawn wrongly.");
                auto status = Figures::table({"Connection_name", "Master_Host", "Master_Port", "Slave_IO_Running", "Slave_SQL_Running", "Seconds_Behind_Master",
                    "Gtid_IO_Pos", "Gtid_Slave_Pos", "Last_IO_Errno", "Last_IO_Error", "Last_SQL_Errno", "Last_SQL_Error", "Slave_SQL_Running_State"});
                Figures::addRow(status, {"east", "db1", "3307", "Connecting", "Yes", "NULL", "0-1-5", "0-1-4", "2003", "Can't connect", "0", "", ""});
                status.nullColumns[0][5] = true;
                const auto channel = MySqlExtras::channels(status).at(0);
                require(channel.name == "east" && channel.source == "db1:3307" && channel.io == "Connecting" && channel.lag.empty() &&
                    channel.ioError == "2003: Can't connect" && channel.sqlError.empty() && channel.gtid == "received 0-1-5 · applied 0-1-4" &&
                    !MySqlExtras::healthy(channel), "Replication channels were read wrongly.");
                require(MySqlExtras::signature("f", "FUNCTION", "int", {{"f", 1, "IN", "a", "int"}}) == "FUNCTION `f`(`a` int) RETURNS int" &&
                    MySqlExtras::signature("p", "PROCEDURE", "", {{"p", 2, "OUT", "b", "int"}, {"p", 1, "IN", "a", "int"}}) == "PROCEDURE `p`(IN `a` int, OUT `b` int)" &&
                    MySqlExtras::schedule("RECURRING", "", "1", "DAY", "2030-01-01 00:00:00", "") == "EVERY 1 DAY STARTS '2030-01-01 00:00:00'" &&
                    MySqlExtras::schedule("RECURRING", "", "1 2", "DAY_HOUR", "", "2031-01-01 00:00:00") == "EVERY '1 2' DAY_HOUR ENDS '2031-01-01 00:00:00'" &&
                    MySqlExtras::schedule("ONE TIME", "2030-01-01 00:00:00", "", "", "", "") == "AT '2030-01-01 00:00:00'" &&
                    MySqlExtras::offset(.5, 1000) == 500 && MySqlExtras::offset(2, 1000) == 1000 && MySqlExtras::offset(std::nan(""), 10) == 10 &&
                    MySqlExtras::isMoment("2024-06-01 00:00:00.000000") && !MySqlExtras::isMoment("2024-06-01' OR 1") &&
                    MySqlExtras::percent(1) == "100%" && MySqlExtras::percent(.125) == "12.5%" && MySqlExtras::percent(.0025) == "0.25%",
                    "Routine signatures, event schedules or the time travel slider were wrong.");
            }
            // Extras on the cowboy_extras database (mysql-extras.sql, and mariadb-extras.sql on MariaDB).
            std::string extras;
            if (g_strcmp0(g_getenv("DBCOWBOY_TEST_MYSQL_EXTRAS"), "1") == 0) {
                std::string extrasAddress = address;
                extrasAddress.replace(extrasAddress.rfind("/cowboy_fixture"), std::string("/cowboy_fixture").size(), "/cowboy_extras");
                const MySqlWorkspace extrasSession(extrasAddress);
                // Histograms: equi-height and singleton on MySQL, JSON_HB on MariaDB; every other column says how to build one.
                const auto histograms = extrasSession.histograms("parcels.zone", nullptr);
                const auto find = [&](const char* name) -> const MySqlExtras::Histogram* {
                    for (const auto& h : histograms.histograms) if (h.name() == name) return &h;
                    return nullptr;
                };
                const auto weight = find("parcels.weight"), zone = find("parcels.zone");
                require(histograms.note.empty() && weight && zone, ("Histograms were missing: " + histograms.note).c_str());
                double total = 0;
                for (const auto& b : weight->buckets) total += b.share;
                std::vector<std::string> zones;
                for (const auto& b : zone->buckets) zones.push_back(b.from);
                const auto histogramReport = MySqlExtras::histogramReport(histograms);
                require(weight->buckets.size() == 8 && weight->buckets.front().from == "0" && weight->buckets.back().to == "100" && std::abs(total - 1) < .02 &&
                    std::ranges::all_of(weight->buckets, [](const auto& b) { return b.distinct > 0; }) && !weight->updated.empty() &&
                    zones == std::vector<std::string>{"east", "north", "south", "west"} &&
                    std::ranges::all_of(zone->buckets, [](const auto& b) { return std::abs(b.share - .25) < 1e-6; }) &&
                    (maria ? weight->type == "JSON_HB" && weight->sampling.find("100") != std::string::npos
                           : weight->type == "equi-height" && weight->sampling == "100% of rows" && zone->type == "singleton") &&
                    std::ranges::any_of(histograms.without, [](const auto& c) { return c[0] == "parcels" && c[1] == "id"; }) &&
                    std::ranges::none_of(histograms.without, [](const auto& c) { return c[1] == "weight"; }) &&
                    std::ranges::any_of(histograms.without, [](const auto& c) { return c[1] == "details"; }) == maria &&
                    std::ranges::any_of(histogramReport.facts, [](const auto& f) { return f.name == "Column" && f.value == "parcels.zone"; }) &&
                    std::ranges::count(histogramReport.figure->marks, std::string("series:0"), &FigureMark::role) == 4 &&
                    std::ranges::any_of(histogramReport.sections.at(2).table.rows, [&](const auto& r) { return r[3] == MySqlExtras::createHistogram(maria, "parcels", "id"); }),
                    "Histograms were read wrongly.");
                // Time travel: MariaDB's prices table at each recorded change; MySQL says it has no system versioning.
                const auto travel = extrasSession.timeTravel("", 1, "", nullptr);
                if (maria) {
                    std::vector<std::string> days;
                    for (const auto& c : travel.changes) days.push_back(c.moment.substr(0, 10));
                    require(travel.tables == std::vector<std::string>{"prices"} && days == std::vector<std::string>{"2024-01-01", "2024-06-01", "2025-01-01"} &&
                        travel.changes[0].offset == 0 && travel.count == 2 && travel.currentCount == 2 && travel.moment == travel.now && travel.fraction == 1,
                        ("MariaDB time travel read the range wrongly: " + travel.note).c_str());
                    const auto middle = extrasSession.timeTravel("prices", 0, travel.changes[1].moment, nullptr);
                    const auto earliest = extrasSession.timeTravel("prices", 0, "", nullptr);
                    const auto halfway = extrasSession.timeTravel("prices", .5, "", nullptr);
                    const auto travelReport = MySqlExtras::timeTravelReport(middle);
                    std::vector<std::string> prices, firstPrices;
                    for (const auto& row : middle.rows->rows) prices.push_back(row[0] + ":" + row[2]);
                    for (const auto& row : earliest.rows->rows) firstPrices.push_back(row[2]);
                    require(middle.count == 3 && prices == std::vector<std::string>{"1:5.50", "2:6.00", "3:7.00"} &&
                        std::abs(middle.fraction - static_cast<double>(travel.changes[1].offset) / static_cast<double>(middle.span)) < 1e-3 &&
                        earliest.moment == earliest.earliest && earliest.count == 2 && firstPrices == std::vector<std::string>{"5.00", "6.00"} &&
                        halfway.fraction > .49 && halfway.fraction < .51 && halfway.moment > travel.changes[2].moment && halfway.count == 2 &&
                        std::ranges::count_if(travelReport.figure->marks, [](const auto& m) { return m.key.starts_with("change:"); }) == 3 &&
                        travelReport.sections.at(0).table.rows.size() == 3, "MariaDB time travel showed the wrong rows.");
                } else require(!travel.rows && travel.note.find("MariaDB") != std::string::npos && !MySqlExtras::timeTravelReport(travel).figure,
                    "MySQL time travel didn't say it needs MariaDB.");
                // Replication on a server that isn't a replica, for an account without the monitoring privileges.
                const auto replication = extrasSession.replication(nullptr);
                const auto replicationReport = MySqlExtras::replicationReport(replication);
                require(!replication.channels && replication.channelNote.find(maria ? "SLAVE MONITOR" : "REPLICATION CLIENT") != std::string::npos &&
                    !replication.replicas && replication.replicaNote.find(maria ? "REPLICATION MASTER ADMIN" : "REPLICATION SLAVE") != std::string::npos &&
                    !replication.binaryLog && replication.binaryLogNote.find(maria ? "log_bin is off" : "REPLICATION CLIENT") != std::string::npos &&
                    MySqlExtras::role(replication).starts_with(maria ? "Not a source" : "Writes a binary log") && !replication.galera() &&
                    replicationReport.sections.size() == 3 && replicationReport.figure && replicationReport.caption.find("privilege") != std::string::npos,
                    ("Replication without privileges was reported wrongly: " + MySqlExtras::role(replication)).c_str());
                // Schema objects with their definitions.
                const auto objects = extrasSession.objects(nullptr);
                const auto objectReport = MySqlExtras::objectReport(objects);
                auto cell = [](const std::optional<Result>& table, const char* column, size_t row = 0) -> std::string {
                    if (!table || row >= table->rows.size()) return "";
                    const auto at = std::ranges::find(table->columns, column);
                    return at == table->columns.end() ? "" : table->rows[row][static_cast<size_t>(at - table->columns.begin())];
                };
                std::vector<std::string> generated;
                if (objects.generated) for (size_t i = 0; i < objects.generated->rows.size(); ++i) generated.push_back(cell(objects.generated, "Column", i) + ":" + cell(objects.generated, "Kind", i));
                require(objects.routines && objects.routines->rows.size() == 2 && cell(objects.routines, "Signature").starts_with("FUNCTION `is_heavy`(`weight` int") &&
                    cell(objects.routines, "Definition").ends_with("RETURN weight > 50") &&
                    cell(objects.routines, "Signature", 1).starts_with("PROCEDURE `parcels_in_zone`(IN `wanted` varchar(10), OUT `total` int") &&
                    objects.triggers && objects.triggers->rows.size() == 1 && cell(objects.triggers, "Definition").find("BEFORE INSERT ON `parcels` FOR EACH ROW\nSET NEW.weight") != std::string::npos &&
                    objects.events && objects.events->rows.size() == 1 && cell(objects.events, "Schedule") == "EVERY 1 DAY STARTS '2030-01-01 00:00:00'" && cell(objects.events, "Status") == "DISABLED" &&
                    objects.invisible && objects.invisible->rows.size() == 1 && cell(objects.invisible, "Index") == "parcels_weight" && cell(objects.invisible, "Columns") == "`weight`" &&
                    cell(objects.invisible, "To use it again").ends_with(maria ? "NOT IGNORED;" : "VISIBLE;") &&
                    generated == std::vector<std::string>{"label:Virtual", "heavy:Stored"} &&
                    objects.json && objects.json->rows.size() == 1 && cell(objects.json, "Column") == "details" &&
                    (maria ? objects.sequences && objects.sequences->rows.size() == 1 && cell(objects.sequences, "Next value not cached") == "1000" &&
                             cell(objects.sequences, "Increment") == "10" && cell(objects.sequences, "Definition").find("increment by 10") != std::string::npos
                           : !objects.sequences) &&
                    objectReport.sections.size() == (maria ? 7u : 6u) && objectReport.figure && !objects.scheduler.empty(),
                    ("Schema objects were read wrongly: " + objects.routineNote + objects.triggerNote + objects.eventNote + objects.sequenceNote + objects.invisibleNote + objects.jsonNote).c_str());
                // Activity: an idle connection sleeps while the view reads; hiding sleeping connections leaves it out.
                std::unique_ptr<MYSQL, decltype(&mysql_close)> idle(mysql_init(nullptr), mysql_close);
                const unsigned disabledTls = SSL_MODE_DISABLED;
                const bool getKey = true;
                mysql_options(idle.get(), MYSQL_OPT_SSL_MODE, &disabledTls);
                mysql_options(idle.get(), MYSQL_OPT_GET_SERVER_PUBLIC_KEY, &getKey);
                std::unique_ptr<GUri, decltype(&g_uri_unref)> parsed(g_uri_parse(extrasAddress.c_str(), G_URI_FLAGS_HAS_PASSWORD, nullptr), g_uri_unref);
                require(parsed && mysql_real_connect(idle.get(), "127.0.0.1", "cowboy_reader", "cowboy-mysql-fixture", "cowboy_extras",
                    static_cast<unsigned>(g_uri_get_port(parsed.get())), nullptr, 0), "The idle MySQL connection could not open.");
                const auto idleId = static_cast<long long>(mysql_thread_id(idle.get()));
                auto activity = extrasSession.activity(false, nullptr);
                const auto sleeper = std::ranges::find(activity.connections, idleId, &MySqlExtras::Connection::id);
                const auto shownAll = MySqlExtras::activityReport(activity).sections.at(0).table.rows.size();
                activity.hideSleeping = true;
                const auto hidden = MySqlExtras::activityReport(activity);
                require(sleeper != activity.connections.end() && sleeper->command == "Sleep" && sleeper->user == "cowboy_reader" && sleeper->database == "cowboy_extras" &&
                    std::ranges::any_of(activity.connections, [&](const auto& c) { return c.id == activity.self && c.command == "Query"; }) &&
                    activity.source == (maria ? "information_schema.PROCESSLIST" : "performance_schema.threads") &&
                    (maria ? activity.note.find("performance_schema is off") != std::string::npos : activity.note.find("PROCESSLIST") == std::string::npos) &&
                    std::ranges::none_of(hidden.sections.at(0).table.rows, [](const auto& r) { return r[4] == "Sleep"; }) &&
                    hidden.sections.at(0).table.rows.size() < shownAll &&
                    std::ranges::any_of(hidden.facts, [](const auto& f) { return f.name == "Sleeping" && f.value != "0"; }),
                    ("Activity was read wrongly: " + activity.source + " " + activity.note).c_str());
                if (const auto limitedExtras = g_getenv("DBCOWBOY_TEST_MARIADB_HISTORY_LIMITED_URI"); maria && limitedExtras) {
                    const auto denied = MySqlWorkspace(limitedExtras).histograms("", nullptr);
                    require(denied.histograms.empty() && denied.note.find("SELECT on mysql.column_stats") != std::string::npos,
                        "MariaDB histograms without the grant were reported wrongly.");
                }
                extras = ", extras";
            }
            // Replication on a real replica and on its source (local only: a source and replica container pair, read with an
            // account that has the monitoring privileges). Each is checked on its own, so each can run where it is reachable.
            if (const auto replicaAddress = g_getenv("DBCOWBOY_TEST_MYSQL_REPLICA_URI")) {
                const auto onReplica = MySqlWorkspace(replicaAddress).replication(nullptr);
                const auto replicaReport = MySqlExtras::replicationReport(onReplica);
                require(onReplica.channels && onReplica.channels->size() == 1, ("The replica's channel was missing: " + onReplica.channelNote).c_str());
                const auto& link = onReplica.channels->front();
                require(link.io == "Yes" && link.sql == "Yes" && link.lag == "0" && link.ioError.empty() && link.sqlError.empty() && !link.source.empty() &&
                    link.gtid.find("applied") != std::string::npos && MySqlExtras::role(onReplica).starts_with("Replica of " + link.source) &&
                    std::ranges::any_of(replicaReport.facts, [](const auto& f) { return f.name == "Read only" && f.value == "Yes"; }) &&
                    std::ranges::any_of(replicaReport.figure->marks, [](const auto& m) { return m.role == "teal"; }) &&
                    replicaReport.sections.at(0).table.rows.size() == 1,
                    ("Replication on a real replica was read wrongly: " + MySqlExtras::role(onReplica)).c_str());
                extras += ", replication on a replica";
            }
            if (const auto sourceAddress = g_getenv("DBCOWBOY_TEST_MYSQL_SOURCE_URI")) {
                const auto onSource = MySqlWorkspace(sourceAddress).replication(nullptr);
                const auto sourceReport = MySqlExtras::replicationReport(onSource);
                require(onSource.channels && onSource.channels->empty() && onSource.replicas && onSource.replicas->rows.size() == 1 &&
                    onSource.binaryLog && onSource.binaryLog->rows.size() == 1 && MySqlExtras::role(onSource).find("Source for 1 replica") != std::string::npos &&
                    sourceReport.sections.at(1).table.rows.size() == 1 &&
                    std::ranges::any_of(sourceReport.figure->marks, [](const auto& m) { return m.role == "series:0"; }),
                    ("Replication on a source was read wrongly: " + MySqlExtras::role(onSource) + " " + onSource.replicaNote + " " + onSource.binaryLogNote).c_str());
                extras += ", replication on a source";
            }
            if (g_strcmp0(g_getenv("DBCOWBOY_TEST_EDITS"), "1") == 0) extras += checkMySqlEdits(address);
            std::cout << expected << " schema browsing, paging, generated columns, read-only SQL, query plans, server status, health, plugins, search" << extras << " passed.\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
}
