// Reviewed row edits for Cassandra and ScyllaDB, for `dbcowboy --check-cql` (selftest/cql.inc), as the Windows
// edition's DbCowboy.CqlChecks/EditChecks.cs. checkCqlEditsOffline needs no server; checkCqlEdits runs on cowboy_edits
// (.github/fixtures/cql-edits.cql) when DBCOWBOY_TEST_EDITS=1, as cowboy_writer / cowboy-cql-writer and as the reader.
// Included inside main.cpp's anonymous namespace.

namespace CqlEditChecks {

inline void require(bool condition, const std::string& detail) {
    if (!condition) throw std::runtime_error("Row edits: " + detail);
}

inline void refused(const std::function<void()>& action, const std::string& expected, const std::string& what) {
    try { action(); }
    catch (const std::exception& error) {
        require(std::string(error.what()).find(expected) != std::string::npos, what + " failed with the wrong message: " + error.what());
        return;
    }
    throw std::runtime_error("Row edits: " + what + " was accepted.");
}

inline const CqlEdits::UserTypes& types() {
    static const CqlEdits::UserTypes known{{"address", {{"street", CqlEdits::parseType("text")}, {"city", CqlEdits::parseType("text")}, {"zip", CqlEdits::parseType("int")}}}};
    return known;
}

inline std::string normalized(const std::string& input, const std::string& type) { return CqlEdits::normalize(input, CqlEdits::parseType(type), types()); }

inline EngineChanges::Change change(EngineChanges::Kind kind, const std::string& table, std::vector<std::pair<std::string, std::optional<std::string>>> values,
                                    std::vector<std::pair<std::string, std::optional<std::string>>> original, const CqlEdits::Shape& shape) {
    EngineChanges::Change made;
    made.kind = kind;
    made.table = table;
    for (auto& [name, value] : values) made.values.push_back({name, value});
    for (auto& [name, value] : original) {
        const auto column = shape.find(name);
        made.original.emplace_back(name, CqlEdits::cell(value, column ? column->type : CqlEdits::parseType("text")));
        if (column && column->key()) made.key.emplace_back(name, made.original.back().second);
    }
    return made;
}

// Types, literals, toJson() values and statements, without a server.
inline void checkCqlEditsOffline() {
    using CqlEdits::parseType;
    const auto map = parseType("frozen<map<text, frozen<address>>>");
    require(map.name == "map" && map.arguments[1].name == "address" && map.arguments[1].isUserType() && parseType("vector<float, 3>").size == 3 &&
        parseType("tuple<int, text, blob>").arguments.size() == 3 && parseType("frozen<\"Odd Type\">").name == "Odd Type" &&
        parseType("list<frozen<set<int>>>").text() == "list<set<int>>", "Column types were read wrongly.");
    const std::tuple<const char*, const char*, const char*> good[] = {
        {"42", "int", "42"}, {"-9223372036854775808", "bigint", "-9223372036854775808"}, {"12345678901234567890123", "varint", "12345678901234567890123"},
        {"19.990", "decimal", "19.990"}, {"NaN", "double", "NaN"}, {"2.5e-3", "float", "2.5e-3"}, {"TRUE", "boolean", "true"},
        {"5B6962DD-3F90-4C93-8F61-EABFB4A03E57", "uuid", "5b6962dd-3f90-4c93-8f61-eabfb4a03e57"}, {"0xCAFE", "blob", "0xcafe"}, {"0x", "blob", "0x"},
        {"2024-03-01 10:15:30.125+0000", "timestamp", "'2024-03-01 10:15:30.125+0000'"}, {"'2024-03-01T10:15:30Z'", "timestamp", "'2024-03-01T10:15:30+0000'"},
        {"1709288130125", "timestamp", "1709288130125"}, {"2024-03-01", "date", "'2024-03-01'"}, {"08:30:00.25", "time", "'08:30:00.25'"},
        {"10.0.0.1", "inet", "'10.0.0.1'"}, {"::1", "inet", "'::1'"}, {"1h30m", "duration", "1h30m"}, {"P1DT2H", "duration", "P1DT2H"},
        {" [3,1 , 2] ", "list<int>", "[3, 1, 2]"}, {"{'b','a'}", "set<text>", "{'b', 'a'}"}, {"{}", "set<text>", "{}"},
        {"{'boxes':4,'it''s':1}", "map<text, int>", "{'boxes': 4, 'it''s': 1}"}, {"(7, 'seven')", "frozen<tuple<int, text>>", "(7, 'seven')"},
        {"(7, null)", "tuple<int, text>", "(7, null)"}, {"{ZIP: 85638, street: '1 Main', city: null}", "frozen<address>", "{street: '1 Main', city: null, zip: 85638}"},
        {"[{'a': 1}, {}]", "frozen<list<frozen<map<text, int>>>>", "[{'a': 1}, {}]"}, {"[0.5, 1, -2]", "vector<float, 3>", "[0.5, 1, -2]"},
        {"{'2024-03-01': [1]}", "map<date, frozen<list<int>>>", "{'2024-03-01': [1]}"}};
    for (const auto& [input, type, expected] : good) {
        const auto value = normalized(input, type);
        require(value == expected, std::string(input) + " as " + type + " became " + value + ", not " + expected + ".");
    }
    const std::tuple<const char*, const char*, const char*> bad[] = {
        {"12; DROP TABLE x", "int", "unexpected text"}, {"2147483648", "int", "whole number from"}, {"1.5", "int", "whole number"}, {"0xABC", "blob", "two hex digits"},
        {"[1, 'two']", "list<int>", "isn't quoted"}, {"['a'", "list<text>", "] or a comma"}, {"{'a': 1}", "set<text>", "} or a comma"}, {"abc", "list<text>", "[ to start"},
        {"(1)", "tuple<int, text>", "2 values"}, {"{zip: 1, zip: 2}", "address", "given twice"}, {"{planet: 'x'}", "address", "no field planet"},
        {"[1, 2]", "vector<float, 3>", "exactly 3"}, {"null", "int", "choose SQL NULL"}, {"[null]", "list<int>", "whole number"},
        {"5b6962dd-3f90-4c93-8f61-eabfb4a03e57", "timeuuid", "version 1"}, {"yesterday", "date", "2024-03-01"}, {"999.1.1.1", "inet", "IP address"},
        {"unquoted", "map<text, int>", "{ to start"}, {"'x') IF EXISTS; --", "list<text>", "[ to start"}};
    for (const auto& [input, type, expected] : bad)
        refused([&] { (void)normalized(input, type); }, expected, std::string(input) + " as " + type);
    require(CqlEdits::literal(std::string("O'Hara ' OR 1=1"), parseType("text"), types()) == "'O''Hara '' OR 1=1'" &&
        CqlEdits::literal(std::nullopt, parseType("int"), types()) == "null" && CqlEdits::editForm("'O''Hara'", parseType("varchar")) == "O'Hara" &&
        !CqlEdits::editForm("null", parseType("int")) && CqlEdits::editForm("[1]", parseType("list<int>")) == "[1]",
        "Text values were not quoted exactly, or edit forms were wrong.");
    refused([&] { (void)CqlEdits::literal(std::string("café"), parseType("ascii"), types()); }, "only ASCII", "Non-ASCII text in an ascii column");

    // What toJson() writes, as literals.
    const std::tuple<const char*, const char*, const char*> json[] = {
        {"\"2024-03-01 10:15:31.000Z\"", "timestamp", "'2024-03-01 10:15:31.000+0000'"}, {"2.75", "double", "2.75"}, {"19.99", "decimal", "19.99"},
        {"12345678901234567890", "varint", "12345678901234567890"}, {"\"0x00ff10\"", "blob", "0x00ff10"}, {"NaN", "float", "NaN"}, {"true", "boolean", "true"},
        {"\"08:30:00.000000000\"", "time", "'08:30:00.000000000'"}, {"\"2024-03-01\"", "date", "'2024-03-01'"}, {"\"O'Neil\"", "text", "'O''Neil'"},
        {"{\"boxes\": 4, \"crates\": 1}", "map<text, int>", "{'boxes': 4, 'crates': 1}"}, {"{\"1\": \"one\"}", "map<int, text>", "{1: 'one'}"},
        {"{\"5b6962dd-3f90-4c93-8f61-eabfb4a03e57\": 1}", "map<uuid, int>", "{5b6962dd-3f90-4c93-8f61-eabfb4a03e57: 1}"},
        {"[7, \"seven\"]", "frozen<tuple<int, text>>", "(7, 'seven')"}, {"[\"cold\", \"fragile\"]", "set<text>", "{'cold', 'fragile'}"},
        {"{\"street\": \"O'Neil\", \"city\": null, \"zip\": 1}", "address", "{street: 'O''Neil', city: null, zip: 1}"},
        {"[{\"a\": 1}, {\"b\": 2}]", "frozen<list<frozen<map<text, int>>>>", "[{'a': 1}, {'b': 2}]"}, {"null", "int", "null"}, {"\"1h30m\"", "duration", "1h30m"},
        {"\"caf\\u00e9 \\ud83e\\udd20\"", "text", "'café 🤠'"}};
    for (const auto& [input, type, expected] : json) {
        const auto value = CqlEdits::fromJson(std::optional<std::string>(input), parseType(type), types());
        require(value == expected, std::string("toJson ") + input + " as " + type + " became " + value + ".");
    }
    refused([&] { (void)CqlEdits::fromJson(std::optional<std::string>("\"0x00'); DROP\""), parseType("blob"), types()); }, "two hex digits", "A malformed blob from the server");

    // Statements: an insert IF NOT EXISTS, edits IF their originals, a static-only edit by partition, deletes IF the originals or IF EXISTS.
    const CqlEdits::Shape shape{"legs", CqlEdits::Shape::ordered({{"region", "partition_key", 0, "text"}, {"depot", "partition_key", 1, "text"},
        {"day", "clustering", 0, "date"}, {"seq", "clustering", 1, "int"}, {"note", "regular", -1, "text"}, {"eta", "regular", -1, "time"},
        {"crew", "static", -1, "text"}}), types()};
    std::vector<std::string> order;
    for (const auto& c : shape.columns) order.push_back(c.name);
    require(order == std::vector<std::string>{"region", "depot", "day", "seq", "crew", "eta", "note"}, "Columns were not in SELECT * order.");
    using EngineChanges::Kind;
    const auto row = [](std::optional<std::string> note, std::optional<std::string> eta, std::optional<std::string> crew) {
        return std::vector<std::pair<std::string, std::optional<std::string>>>{{"region", "west"}, {"depot", "alpha"}, {"day", "'2024-03-01'"}, {"seq", "1"},
            {"crew", crew}, {"eta", eta}, {"note", note}};
    };
    const auto insert = change(Kind::insert, "legs", {{"seq", "3"}, {"region", "west"}, {"depot", "alpha"}, {"day", "2024-03-02"}, {"note", "it's"}}, {}, shape);
    const auto insertSql = CqlEdits::statement("ks", shape, insert);
    require(insertSql == R"(INSERT INTO "ks"."legs" ("region", "depot", "day", "seq", "note") VALUES ('west', 'alpha', '2024-03-02', 3, 'it''s') IF NOT EXISTS)",
        "The insert was wrong: " + insertSql);
    require(CqlEdits::checkInsert(shape, change(Kind::insert, "legs", {{"region", "w"}, {"note", "x"}}, {}, shape)).find("set depot, day, seq") != std::string::npos,
        "An insert without its key was allowed.");
    const auto edit = change(Kind::update, "legs", {{"note", "North!"}, {"eta", std::nullopt}}, row("North", "'08:30:00.000000000'", "Ada"), shape);
    const auto editSql = CqlEdits::statement("ks", shape, edit);
    require(editSql == R"(UPDATE "ks"."legs" SET "eta" = null, "note" = 'North!' WHERE "region" = 'west' AND "depot" = 'alpha' AND "day" = '2024-03-01' AND "seq" = 1 IF "eta" = '08:30:00.000000000' AND "note" = 'North')",
        "The edit was wrong: " + editSql);
    const auto guarded = CqlEdits::statement("ks", shape, change(Kind::update, "legs", {{"eta", "09:00:00"}}, row("North", std::nullopt, "Ada"), shape));
    require(guarded.ends_with(R"(IF "eta" = null AND "note" = 'North')"), "An edit of an empty column didn't also check one that holds a value: " + guarded);
    const auto crew = change(Kind::update, "legs", {{"crew", "Bo"}}, row("North", std::nullopt, "Ada"), shape);
    const auto crewSql = CqlEdits::statement("ks", shape, crew);
    require(crewSql == R"(UPDATE "ks"."legs" SET "crew" = 'Bo' WHERE "region" = 'west' AND "depot" = 'alpha' IF "crew" = 'Ada')" &&
        CqlEdits::reviewValues("Cassandra", shape, crew).find("every row of the partition") != std::string::npos,
        "A static-only edit didn't name just the partition: " + crewSql);
    refused([&] { (void)CqlEdits::statement("ks", shape, change(Kind::update, "legs", {{"seq", "2"}}, row("North", std::nullopt, "Ada"), shape)); },
        "part of the primary key", "An edit of a key column");
    const auto remove = change(Kind::remove, "legs", {}, row("North", std::nullopt, "Ada"), shape);
    const auto removeSql = CqlEdits::statement("ks", shape, remove);
    require(removeSql == R"(DELETE FROM "ks"."legs" WHERE "region" = 'west' AND "depot" = 'alpha' AND "day" = '2024-03-01' AND "seq" = 1 IF "eta" = null AND "note" = 'North')" &&
        CqlEdits::statement("ks", shape, change(Kind::remove, "legs", {}, row(std::nullopt, std::nullopt, "Ada"), shape)).ends_with("IF EXISTS"),
        "The delete was wrong: " + removeSql);
    require(CqlEdits::reviewValues("ScyllaDB", shape, edit) == "Row: region = 'west', depot = 'alpha', day = '2024-03-01', seq = 1\neta = '08:30:00.000000000' → null\nnote = 'North' → 'North!'" &&
        CqlEdits::reviewValues("ScyllaDB", shape, remove).find("writing a tombstone") != std::string::npos &&
        CqlEdits::reviewValues("ScyllaDB", shape, insert).find("upsert") != std::string::npos &&
        CqlEdits::guidance("Cassandra").find("can't be atomic") != std::string::npos && CqlEdits::guidance("Cassandra").find("tombstone") != std::string::npos,
        "The review wording was wrong: " + CqlEdits::reviewValues("ScyllaDB", shape, edit));
    const auto conflict = CqlEdits::conflict(shape, edit, 1, 3, "note = North!");
    require(conflict == "Change 2 of 3 (Update on legs, region = 'west', depot = 'alpha', day = '2024-03-01', seq = 1) was not applied: the row changed or was deleted "
        "since it was staged (now note = North!). The change before it was written and stays written. 2 unapplied changes stay staged.",
        "The conflict message was wrong: " + conflict);
}

// ---- Against cowboy_edits ----

// A plain driver session for resetting the fixture and reading back what was written.
class Plain {
    CassCluster* cluster = cass_cluster_new();
    CassSession* session = cass_session_new();

public:
    Plain(const std::string& host, int port, const std::string& user, const std::string& password) {
        cass_cluster_set_contact_points(cluster, host.c_str());
        cass_cluster_set_port(cluster, port);
        cass_cluster_set_protocol_version(cluster, 4);
        cass_cluster_set_whitelist_filtering(cluster, host.c_str());
        cass_cluster_set_credentials(cluster, user.c_str(), password.c_str());
        auto future = cass_session_connect_keyspace(session, cluster, "cowboy_edits");
        const auto code = cass_future_error_code(future);
        cass_future_free(future);
        if (code != CASS_OK) throw std::runtime_error(std::string("Row edits: the writer couldn't connect: ") + cass_error_desc(code));
    }
    ~Plain() {
        auto closing = cass_session_close(session);
        cass_future_wait(closing);
        cass_future_free(closing);
        cass_session_free(session);
        cass_cluster_free(cluster);
    }
    Plain(const Plain&) = delete;
    Plain& operator=(const Plain&) = delete;

    // Runs a statement; for a SELECT of one toJson() column, the first row's text, "null", or "no row".
    std::string run(const std::string& cql, CassConsistency level = CASS_CONSISTENCY_ONE) {
        auto statement = cass_statement_new(cql.c_str(), 0);
        cass_statement_set_consistency(statement, level);
        auto future = cass_session_execute(session, statement);
        cass_statement_free(statement);
        std::string out = "no row";
        if (const auto code = cass_future_error_code(future); code != CASS_OK) {
            const char* message{};
            size_t length{};
            cass_future_error_message(future, &message, &length);
            const std::string detail(message, length);
            cass_future_free(future);
            throw std::runtime_error("Row edits: " + cql + " failed: " + detail);
        }
        if (auto result = cass_future_get_result(future)) {
            if (const auto row = cass_result_first_row(result); row && cass_result_column_count(result) > 0) {
                const auto value = cass_row_get_column(row, 0);
                const char* chars{};
                size_t length{};
                out = cass_value_is_null(value) ? "null" : cass_value_get_string(value, &chars, &length) == CASS_OK ? std::string(chars, length) : "?";
            }
            cass_result_free(result);
        }
        cass_future_free(future);
        return out;
    }

    std::string json(const std::string& column, const std::string& table, const std::string& where) {
        return run("SELECT toJson(" + column + ") FROM " + table + " WHERE " + where, CASS_CONSISTENCY_SERIAL);
    }

    // The fixture's rows again: TRUNCATE (MODIFY allows it), then the rows of cql-edits.cql.
    void reset() {
        for (const auto* table : {"parcels", "legs", "manifests", "tallies"}) run(std::string("TRUNCATE ") + table, CASS_CONSISTENCY_ALL);
        for (const auto* statement : {
                 "INSERT INTO parcels (id, label, weight, price, shipped, tag, fragile, ref, serial) VALUES (1, 'Saddle', 2.5, 19.99, '2024-03-01 10:15:30.125+0000', 0x00ff10, true, 5b6962dd-3f90-4c93-8f61-eabfb4a03e57, 12345678901234567890)",
                 "INSERT INTO parcels (id, label, weight, price, tag) VALUES (2, 'Lasso', 0.1, 5.00, 0xcafe)",
                 "INSERT INTO parcels (id, label) VALUES (3, 'O''Hara spurs')",
                 "INSERT INTO legs (region, depot, day, seq, note, eta, crew) VALUES ('west', 'alpha', '2024-03-01', 1, 'North', '08:30:00', 'Ada')",
                 "INSERT INTO legs (region, depot, day, seq, note) VALUES ('west', 'alpha', '2024-03-01', 2, 'North east')",
                 "INSERT INTO legs (region, depot, day, seq, note) VALUES ('east', 'beta', '2024-03-02', 1, 'South')",
                 "INSERT INTO manifests (id, tags, stops, counts, origin, dest, pair, history) VALUES ('m-1', {'cold', 'fragile'}, [3, 1, 2], {'boxes': 4, 'crates': 1}, "
                 "{street: '1 Main St', city: 'Tombstone', zip: 85638}, {street: '2 Oak Ave', city: 'Dodge', zip: 67801}, (7, 'seven'), [{'a': 1}, {'b': 2}])",
                 "INSERT INTO manifests (id, tags) VALUES ('m-2', {'loose'})",
                 "UPDATE tallies SET visits = visits + 3 WHERE name = 'alpha'"})
            run(statement);
    }
};

// The reader's address with another role and keyspace.
inline std::string derive(const std::string& reader, const std::string& user, const std::string& password, const std::string& keyspace) {
    std::unique_ptr<GUri, decltype(&g_uri_unref)> uri(g_uri_parse(reader.c_str(), G_URI_FLAGS_HAS_PASSWORD, nullptr), g_uri_unref);
    if (!uri) throw std::runtime_error("Row edits: the CQL fixture URI couldn't be read.");
    const auto query = g_uri_get_query(uri.get());
    return std::string(g_uri_get_scheme(uri.get())) + "://" + (user.empty() ? std::string(g_uri_get_user(uri.get())) + ":" + g_uri_get_password(uri.get()) : user + ":" + password) +
        "@" + g_uri_get_host(uri.get()) + ":" + std::to_string(g_uri_get_port(uri.get())) + "/" + keyspace + (query ? std::string("?") + query : "");
}

inline std::vector<EngineChanges::Cell> keyOf(const CqlWorkspace& session, const std::string& table, const std::function<bool(const Result&, size_t)>& pick) {
    const auto page = session.browse(table, {}, nullptr);
    require(page.rows.snapshots.size() == page.rows.rows.size(), table + " was browsed without its row keys.");
    for (size_t r = 0; r < page.rows.rows.size(); ++r)
        if (pick(page.rows, r)) return EngineChanges::Cell::decode(page.rows.snapshots[r]);
    throw std::runtime_error("Row edits: no row of " + table + " matched.");
}

inline std::function<bool(const Result&, size_t)> where(const std::string& column, const std::string& value) {
    return [column, value](const Result& rows, size_t r) {
        const auto at = static_cast<size_t>(std::ranges::find(rows.columns, column) - rows.columns.begin());
        return at < rows.columns.size() && !rows.isNull(r, at) && rows.rows[r][at] == value;
    };
}

inline EngineChanges::Change stage(const CqlWorkspace& session, const std::string& table, EngineChanges::Kind kind, const std::vector<EngineChanges::Cell>& key,
                                   std::vector<EngineChanges::Assignment> values) {
    auto made = session.capture(table, kind, key, nullptr);
    made.values = std::move(values);
    return made;
}

inline EngineChanges::PartialApply stops(const std::function<void()>& apply, const std::string& what) {
    try { apply(); }
    catch (const EngineChanges::PartialApply& stop) { return stop; }
    throw std::runtime_error("Row edits: " + what + " did not stop.");
}

inline std::string originalOf(const EngineChanges::Change& made, const std::string& name) {
    const auto cell = made.originalValue(name);
    return cell ? (cell->type == EngineChanges::Cell::Type::null ? "null" : cell->bytes) : "missing";
}

inline std::string checkCqlEdits(const std::string& reader) {
    using EngineChanges::Kind;
    const auto writer = derive(reader, "cowboy_writer", "cowboy-cql-writer", "cowboy_edits");
    std::unique_ptr<GUri, decltype(&g_uri_unref)> uri(g_uri_parse(writer.c_str(), G_URI_FLAGS_HAS_PASSWORD, nullptr), g_uri_unref);
    Plain plain(g_uri_get_host(uri.get()), g_uri_get_port(uri.get()), "cowboy_writer", "cowboy-cql-writer");
    plain.reset();
    const CqlWorkspace session(writer);
    std::vector<std::string> tables;
    for (const auto& row : session.discover(nullptr).tables.rows) tables.push_back(row[0]);
    require(tables == std::vector<std::string>{"legs", "manifests", "parcels", "tallies"}, "cowboy_edits is not the fixture's keyspace.");

    // What can be edited, and why not.
    const auto parcels = session.describe("parcels", nullptr);
    const auto legs = session.describe("legs", nullptr);
    const auto manifests = session.describe("manifests", nullptr);
    const auto tallies = session.describe("tallies", nullptr);
    std::vector<std::string> legColumns;
    for (const auto& c : legs.columns) legColumns.push_back(c.name);
    require(parcels.readOnly.empty() && parcels.keyed() && parcels.key == std::vector<std::string>{"id"} && !parcels.column("id")->nullable &&
        parcels.column("serial")->type == "varint" && legs.key == std::vector<std::string>{"region", "depot", "day", "seq"} &&
        legColumns == std::vector<std::string>{"region", "depot", "day", "seq", "crew", "eta", "note"} && manifests.readOnly.empty() &&
        manifests.column("origin")->type == "frozen<address>", "The tables' keys or columns were read wrongly.");
    require(tallies.readOnly.find("counter table") != std::string::npos && !tallies.insertable(), "The counter table was not refused: " + tallies.readOnly);

    // Browsing keeps each row's key beside the grid, exactly, not in it.
    const auto browsed = session.browse("legs", {}, nullptr);
    require(browsed.rows.columns == legColumns && browsed.rows.snapshots.size() == 3 &&
        std::ranges::any_of(browsed.rows.snapshots, [](const std::string& s) {
            const auto key = EngineChanges::Cell::decode(s);
            return key.size() == 4 && key[0] == EngineChanges::Cell::text("west") && key[2].bytes == "'2024-03-01'" && key[3].bytes == "2";
        }), "Browsed rows did not carry their keys beside the grid.");

    // A batch across three tables: an insert, edits whose originals are a timestamp with milliseconds, a varint, a double,
    // a UDT and collections (no false conflict), a static-only edit, an edit of empty columns, a delete.
    EngineChanges::Change bridle;
    bridle.kind = Kind::insert;
    bridle.table = "parcels";
    bridle.values = {{"id", "4"}, {"label", "Bridle"}, {"weight", "1.25"}, {"shipped", "2024-03-05 08:00:00.000+0000"}, {"tag", "0x0A0B"}};
    std::vector<EngineChanges::Change> batch{bridle};
    const auto saddle = stage(session, "parcels", Kind::update, keyOf(session, "parcels", where("label", "Saddle")), {{"serial", "1"}, {"shipped", "2024-03-01 10:15:31.000+0000"}});
    require(originalOf(saddle, "shipped") == "'2024-03-01 10:15:30.125+0000'" && originalOf(saddle, "serial") == "12345678901234567890" &&
        originalOf(saddle, "weight") == "2.5" && originalOf(saddle, "tag") == "0x00ff10" && originalOf(saddle, "label") == "Saddle" && saddle.original[0].first == "id",
        "The original row was not captured as exact literals: " + saddle.reviewOriginal());
    batch.push_back(saddle);
    batch.push_back(stage(session, "parcels", Kind::update, keyOf(session, "parcels", where("label", "Lasso")), {{"weight", "0.2"}, {"price", "5.50"}}));
    batch.push_back(stage(session, "legs", Kind::update, keyOf(session, "legs", where("note", "North east")), {{"note", "NE"}}));
    batch.push_back(stage(session, "legs", Kind::update, keyOf(session, "legs", where("note", "North")), {{"crew", "Bo"}}));
    batch.push_back(stage(session, "legs", Kind::remove, keyOf(session, "legs", where("note", "South")), {}));
    const auto m1 = stage(session, "manifests", Kind::update, keyOf(session, "manifests", where("id", "m-1")),
        {{"tags", "{'cold'}"}, {"dest", "{street: '3 Elm', city: 'Abilene', zip: 67410}"}});
    require(originalOf(m1, "dest") == "{street: '2 Oak Ave', city: 'Dodge', zip: 67801}" && originalOf(m1, "pair") == "(7, 'seven')" &&
        originalOf(m1, "history") == "[{'a': 1}, {'b': 2}]" && originalOf(m1, "counts") == "{'boxes': 4, 'crates': 1}",
        "Collections, tuples and user-defined types were not captured as literals: " + m1.reviewOriginal());
    batch.push_back(m1);
    batch.push_back(stage(session, "manifests", Kind::update, keyOf(session, "manifests", where("id", "m-2")), {{"dest", "{street: 'x', zip: 2}"}}));
    require(EngineChanges::summary(batch) == "8 pending changes · 1 insert · 6 edits · 1 delete · nothing has been written yet", "The summary line was wrong: " + EngineChanges::summary(batch));
    const auto plan = [&](size_t i) {
        const auto& made = batch[i];
        return session.statements(made.table == "parcels" ? parcels : made.table == "legs" ? legs : manifests, made).at(0).sql;
    };
    require(plan(0) == R"(INSERT INTO "cowboy_edits"."parcels" ("id", "label", "shipped", "tag", "weight") VALUES (4, 'Bridle', '2024-03-05 08:00:00.000+0000', 0x0a0b, 1.25) IF NOT EXISTS)" &&
        plan(1) == R"(UPDATE "cowboy_edits"."parcels" SET "serial" = 1, "shipped" = '2024-03-01 10:15:31.000+0000' WHERE "id" = 1 IF "serial" = 12345678901234567890 AND "shipped" = '2024-03-01 10:15:30.125+0000')" &&
        plan(4) == R"(UPDATE "cowboy_edits"."legs" SET "crew" = 'Bo' WHERE "region" = 'west' AND "depot" = 'alpha' IF "crew" = 'Ada')" &&
        plan(5) == R"(DELETE FROM "cowboy_edits"."legs" WHERE "region" = 'east' AND "depot" = 'beta' AND "day" = '2024-03-02' AND "seq" = 1 IF "eta" = null AND "note" = 'South')" &&
        plan(7) == R"(UPDATE "cowboy_edits"."manifests" SET "dest" = {street: 'x', zip: 2} WHERE "id" = 'm-2' IF "dest" = null AND "tags" = {'loose'})",
        "The reviewed statements were not the ones that run: " + plan(0) + "\n" + plan(1) + "\n" + plan(4) + "\n" + plan(5) + "\n" + plan(7));
    require(session.reviewValues(parcels, batch[1]).find("serial = 12345678901234567890 → 1") != std::string::npos, "The review's values were wrong.");
    require(plain.json("label", "parcels", "id = 4") == "no row", "Staging wrote to the database.");
    session.apply(batch, nullptr);
    const auto price = plain.json("price", "parcels", "id = 2");
    require(plain.json("label", "parcels", "id = 4") == "\"Bridle\"" && plain.json("tag", "parcels", "id = 4") == "\"0x0a0b\"" &&
        plain.json("serial", "parcels", "id = 1") == "1" && plain.json("shipped", "parcels", "id = 1") == "\"2024-03-01 10:15:31.000Z\"" &&
        plain.json("weight", "parcels", "id = 2") == "0.2" && (price == "5.50" || price == "5.5") &&  // ScyllaDB's toJson() drops trailing zeros
        plain.json("note", "legs", "region = 'west' AND depot = 'alpha' AND day = '2024-03-01' AND seq = 2") == "\"NE\"" &&
        plain.json("crew", "legs", "region = 'west' AND depot = 'alpha'") == "\"Bo\"" &&
        plain.json("note", "legs", "region = 'east' AND depot = 'beta' AND day = '2024-03-02' AND seq = 1") == "no row" &&
        plain.json("tags", "manifests", "id = 'm-1'") == "[\"cold\"]" && plain.json("dest", "manifests", "id = 'm-1'") == R"({"street": "3 Elm", "city": "Abilene", "zip": 67410})" &&
        plain.json("dest", "manifests", "id = 'm-2'") == R"({"street": "x", "city": null, "zip": 2})", "The applied batch did not write what was staged.");

    // Conflict: the second of three changes meets a row that changed since staging. The first stays written, the second
    // and third are not applied and stay staged.
    const std::vector<EngineChanges::Change> conflicted{
        stage(session, "parcels", Kind::update, keyOf(session, "parcels", where("label", "O'Hara spurs")), {{"fragile", "false"}}),
        stage(session, "parcels", Kind::update, keyOf(session, "parcels", where("label", "Lasso")), {{"label", "Lariat"}}),
        stage(session, "manifests", Kind::remove, keyOf(session, "manifests", where("id", "m-1")), {})};
    plain.run("UPDATE parcels SET label = 'Lasso!' WHERE id = 2");
    const auto stopped = stops([&] { session.apply(conflicted, nullptr); }, "A batch meeting a changed row");
    const std::string message = stopped.what();
    require(stopped.applied == 1 && message.starts_with("Change 2 of 3 (Update on parcels, id = 2) was not applied: the row changed or was deleted since it was staged (now label = Lasso!).") &&
        message.ends_with("The change before it was written and stays written. 2 unapplied changes stay staged."), "The conflict message was wrong: " + message);
    require(plain.json("fragile", "parcels", "id = 3") == "false" && plain.json("label", "parcels", "id = 2") == "\"Lasso!\"" &&
        plain.json("id", "manifests", "id = 'm-1'") == "\"m-1\"", "The conflicting batch wrote past its conflict, or not the change before it.");
    // An insert whose key exists, and a delete of a row someone changed.
    EngineChanges::Change twin;
    twin.kind = Kind::insert;
    twin.table = "parcels";
    twin.values = {{"id", "4"}, {"label", "Twin"}};
    const auto taken = stops([&] { session.apply({twin}, nullptr); }, "An insert of an existing key");
    require(taken.applied == 0 && std::string(taken.what()).find("a row with this key already exists") != std::string::npos &&
        std::string(taken.what()).find("Nothing was written.") != std::string::npos, std::string("The existing-key insert message was wrong: ") + taken.what());
    plain.run("UPDATE manifests SET stops = [9] WHERE id = 'm-1'");
    const auto gone = stops([&] { session.apply({conflicted[2]}, nullptr); }, "A delete of a changed row");
    require(gone.applied == 0 && std::string(gone.what()).find("(now ") != std::string::npos && std::string(gone.what()).find("stops = [9]") != std::string::npos &&
        plain.json("id", "manifests", "id = 'm-1'") == "\"m-1\"", std::string("A delete of a changed row was not refused: ") + gone.what());

    // The reader can read the row but not write it: the permission message, nothing written.
    const CqlWorkspace readerSession(derive(reader, "", "", "cowboy_edits"));
    (void)readerSession.describe("parcels", nullptr);
    const auto denied = stage(readerSession, "parcels", Kind::update, keyOf(readerSession, "parcels", where("label", "Bridle")), {{"label", "Mine"}});
    const auto refusedApply = stops([&] { readerSession.apply({denied}, nullptr); }, "Applying as the reader");
    require(refusedApply.applied == 0 && std::string(refusedApply.what()).starts_with("This account can't write to the table parcels") &&
        std::string(refusedApply.what()).find("Nothing was written.") != std::string::npos && plain.json("label", "parcels", "id = 4") == "\"Bridle\"",
        std::string("The reader's batch was not refused with the permission message: ") + refusedApply.what());

    plain.reset();
    return "reviewed row edits";
}

}  // namespace CqlEditChecks
