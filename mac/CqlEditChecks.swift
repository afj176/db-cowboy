import CCql
import Foundation

/// Reviewed row edits for Cassandra and ScyllaDB, for the CQL checks (CqlWorkspace.check), as the Windows edition's
/// DbCowboy.CqlChecks/EditChecks.cs. `offline` needs no server; `live` runs on cowboy_edits (.github/fixtures/cql-edits.cql)
/// when DBCOWBOY_TEST_EDITS=1, as cowboy_writer / cowboy-cql-writer and as the reader.
enum CqlEditChecks {
    struct Failure: LocalizedError {
        let errorDescription: String?
        init(_ message: String) { errorDescription = "Row edits: " + message }
    }

    private static func require(_ condition: Bool, _ detail: @autoclosure () -> String) throws {
        if !condition { throw Failure(detail()) }
    }

    private static func refused(_ expected: String, _ what: String, _ action: () throws -> Void) throws {
        do { try action() } catch {
            try require(error.localizedDescription.contains(expected), "\(what) failed with the wrong message: \(error.localizedDescription)")
            return
        }
        throw Failure("\(what) was accepted.")
    }

    private static func type(_ text: String) -> CqlEdits.CqlType { (try? CqlEdits.parseType(text)) ?? CqlEdits.CqlType(name: "?", arguments: []) }

    private static let types: CqlEdits.UserTypes = [
        "address": [CqlEdits.Field(name: "street", type: type("text")), CqlEdits.Field(name: "city", type: type("text")),
                    CqlEdits.Field(name: "zip", type: type("int"))]
    ]

    private static func normalized(_ input: String, _ name: String) throws -> String { try CqlEdits.normalize(input, try CqlEdits.parseType(name), types) }

    private static func change(_ kind: EngineChanges.Change.Kind, _ table: String, _ values: [(String, String?)], _ original: [(String, String?)],
                               _ shape: CqlEdits.Shape) -> EngineChanges.Change {
        let fields = original.map { pair in EngineChanges.Field(name: pair.0, value: pair.1.map { EngineChanges.Cell.text($0) } ?? EngineChanges.Cell.null) }
        let key: [EngineChanges.Cell] = shape.primaryKey.compactMap { column in fields.first { $0.name == column.name }?.value }
        return EngineChanges.Change(table: table, kind: kind, values: values.map { EngineChanges.Value(name: $0.0, text: $0.1) }, original: fields, key: key)
    }

    /// Types, literals, toJson() values and statements, without a server.
    static func offline() throws {
        let map = try CqlEdits.parseType("frozen<map<text, frozen<address>>>")
        try require(map.name == "map" && map.arguments[1].name == "address" && map.arguments[1].isUserType, "A map type was read wrongly.")
        let vector = try CqlEdits.parseType("vector<float, 3>")
        let tuple = try CqlEdits.parseType("tuple<int, text, blob>")
        let quoted = try CqlEdits.parseType("frozen<\"Odd Type\">")
        let nested = try CqlEdits.parseType("list<frozen<set<int>>>")
        try require(vector.size == 3 && tuple.arguments.count == 3 && quoted.name == "Odd Type" && nested.text == "list<set<int>>", "Column types were read wrongly.")
        let good: [(String, String, String)] = [
            ("42", "int", "42"), ("-9223372036854775808", "bigint", "-9223372036854775808"), ("12345678901234567890123", "varint", "12345678901234567890123"),
            ("19.990", "decimal", "19.990"), ("NaN", "double", "NaN"), ("2.5e-3", "float", "2.5e-3"), ("TRUE", "boolean", "true"),
            ("5B6962DD-3F90-4C93-8F61-EABFB4A03E57", "uuid", "5b6962dd-3f90-4c93-8f61-eabfb4a03e57"), ("0xCAFE", "blob", "0xcafe"), ("0x", "blob", "0x"),
            ("2024-03-01 10:15:30.125+0000", "timestamp", "'2024-03-01 10:15:30.125+0000'"), ("'2024-03-01T10:15:30Z'", "timestamp", "'2024-03-01T10:15:30+0000'"),
            ("1709288130125", "timestamp", "1709288130125"), ("2024-03-01", "date", "'2024-03-01'"), ("08:30:00.25", "time", "'08:30:00.25'"),
            ("10.0.0.1", "inet", "'10.0.0.1'"), ("::1", "inet", "'::1'"), ("1h30m", "duration", "1h30m"), ("P1DT2H", "duration", "P1DT2H"),
            (" [3,1 , 2] ", "list<int>", "[3, 1, 2]"), ("{'b','a'}", "set<text>", "{'b', 'a'}"), ("{}", "set<text>", "{}"),
            ("{'boxes':4,'it''s':1}", "map<text, int>", "{'boxes': 4, 'it''s': 1}"), ("(7, 'seven')", "frozen<tuple<int, text>>", "(7, 'seven')"),
            ("(7, null)", "tuple<int, text>", "(7, null)"), ("{ZIP: 85638, street: '1 Main', city: null}", "frozen<address>", "{street: '1 Main', city: null, zip: 85638}"),
            ("[{'a': 1}, {}]", "frozen<list<frozen<map<text, int>>>>", "[{'a': 1}, {}]"), ("[0.5, 1, -2]", "vector<float, 3>", "[0.5, 1, -2]"),
            ("{'2024-03-01': [1]}", "map<date, frozen<list<int>>>", "{'2024-03-01': [1]}")
        ]
        for (input, name, expected) in good {
            let value = try normalized(input, name)
            try require(value == expected, "\(input) as \(name) became \(value), not \(expected).")
        }
        let bad: [(String, String, String)] = [
            ("12; DROP TABLE x", "int", "unexpected text"), ("2147483648", "int", "whole number from"), ("1.5", "int", "whole number"), ("0xABC", "blob", "two hex digits"),
            ("[1, 'two']", "list<int>", "isn't quoted"), ("['a'", "list<text>", "] or a comma"), ("{'a': 1}", "set<text>", "} or a comma"), ("abc", "list<text>", "[ to start"),
            ("(1)", "tuple<int, text>", "2 values"), ("{zip: 1, zip: 2}", "address", "given twice"), ("{planet: 'x'}", "address", "no field planet"),
            ("[1, 2]", "vector<float, 3>", "exactly 3"), ("null", "int", "choose SQL NULL"), ("[null]", "list<int>", "whole number"),
            ("5b6962dd-3f90-4c93-8f61-eabfb4a03e57", "timeuuid", "version 1"), ("yesterday", "date", "2024-03-01"), ("999.1.1.1", "inet", "IP address"),
            ("unquoted", "map<text, int>", "{ to start"), ("'x') IF EXISTS; --", "list<text>", "[ to start")
        ]
        for (input, name, expected) in bad {
            try refused(expected, "\(input) as \(name)") { _ = try normalized(input, name) }
        }
        let hostile = try CqlEdits.literal("O'Hara ' OR 1=1", type("text"), types)
        let empty = try CqlEdits.literal(nil, type("int"), types)
        try require(hostile == "'O''Hara '' OR 1=1'" && empty == "null", "Text values were not quoted exactly.")
        try require(CqlEdits.editForm("'O''Hara'", type("varchar")) == "O'Hara" && CqlEdits.editForm("null", type("int")) == nil &&
                    CqlEdits.editForm("[1]", type("list<int>")) == "[1]", "Edit forms were wrong.")
        try refused("only ASCII", "Non-ASCII text in an ascii column") { _ = try CqlEdits.literal("café", type("ascii"), types) }

        // What toJson() writes, as literals.
        let json: [(String, String, String)] = [
            ("\"2024-03-01 10:15:31.000Z\"", "timestamp", "'2024-03-01 10:15:31.000+0000'"), ("2.75", "double", "2.75"), ("19.99", "decimal", "19.99"),
            ("12345678901234567890", "varint", "12345678901234567890"), ("\"0x00ff10\"", "blob", "0x00ff10"), ("NaN", "float", "NaN"), ("true", "boolean", "true"),
            ("\"08:30:00.000000000\"", "time", "'08:30:00.000000000'"), ("\"2024-03-01\"", "date", "'2024-03-01'"), ("\"O'Neil\"", "text", "'O''Neil'"),
            ("{\"boxes\": 4, \"crates\": 1}", "map<text, int>", "{'boxes': 4, 'crates': 1}"), ("{\"1\": \"one\"}", "map<int, text>", "{1: 'one'}"),
            ("{\"5b6962dd-3f90-4c93-8f61-eabfb4a03e57\": 1}", "map<uuid, int>", "{5b6962dd-3f90-4c93-8f61-eabfb4a03e57: 1}"),
            ("[7, \"seven\"]", "frozen<tuple<int, text>>", "(7, 'seven')"), ("[\"cold\", \"fragile\"]", "set<text>", "{'cold', 'fragile'}"),
            ("{\"street\": \"O'Neil\", \"city\": null, \"zip\": 1}", "address", "{street: 'O''Neil', city: null, zip: 1}"),
            ("[{\"a\": 1}, {\"b\": 2}]", "frozen<list<frozen<map<text, int>>>>", "[{'a': 1}, {'b': 2}]"), ("null", "int", "null"), ("\"1h30m\"", "duration", "1h30m"),
            ("\"caf\\u00e9 \\ud83e\\udd20\"", "text", "'café 🤠'")
        ]
        for (input, name, expected) in json {
            let value = try CqlEdits.fromJson(input, try CqlEdits.parseType(name), types)
            try require(value == expected, "toJson \(input) as \(name) became \(value).")
        }
        try refused("two hex digits", "A malformed blob from the server") { _ = try CqlEdits.fromJson("\"0x00'); DROP\"", type("blob"), types) }

        // Statements: an insert IF NOT EXISTS, edits IF their originals, a static-only edit by partition, deletes IF the originals or IF EXISTS.
        let raw: [(name: String, kind: String, position: Int, type: String)] = [
            ("region", "partition_key", 0, "text"), ("depot", "partition_key", 1, "text"), ("day", "clustering", 0, "date"), ("seq", "clustering", 1, "int"),
            ("note", "regular", -1, "text"), ("eta", "regular", -1, "time"), ("crew", "static", -1, "text")
        ]
        let shape = CqlEdits.Shape(table: "legs", columns: try CqlEdits.Shape.ordered(raw), types: types)
        let order: [String] = ["region", "depot", "day", "seq", "crew", "eta", "note"]
        try require(shape.columns.map(\.name) == order, "Columns were not in SELECT * order.")
        func row(_ note: String?, _ eta: String?, _ crew: String?) -> [(String, String?)] {
            [("region", "west"), ("depot", "alpha"), ("day", "'2024-03-01'"), ("seq", "1"), ("crew", crew), ("eta", eta), ("note", note)]
        }
        let insert = change(.insert, "legs", [("seq", "3"), ("region", "west"), ("depot", "alpha"), ("day", "2024-03-02"), ("note", "it's")], [], shape)
        let insertSql = try CqlEdits.statement("ks", shape, insert)
        try require(insertSql == #"INSERT INTO "ks"."legs" ("region", "depot", "day", "seq", "note") VALUES ('west', 'alpha', '2024-03-02', 3, 'it''s') IF NOT EXISTS"#,
                    "The insert was wrong: \(insertSql)")
        try require(CqlEdits.checkInsert(shape, change(.insert, "legs", [("region", "w"), ("note", "x")], [], shape))?.contains("set depot, day, seq") == true,
                    "An insert without its key was allowed.")
        let edit = change(.update, "legs", [("note", "North!"), ("eta", nil)], row("North", "'08:30:00.000000000'", "Ada"), shape)
        let editSql = try CqlEdits.statement("ks", shape, edit)
        try require(editSql == #"UPDATE "ks"."legs" SET "eta" = null, "note" = 'North!' WHERE "region" = 'west' AND "depot" = 'alpha' AND "day" = '2024-03-01' AND "seq" = 1 IF "eta" = '08:30:00.000000000' AND "note" = 'North'"#,
                    "The edit was wrong: \(editSql)")
        let guarded = try CqlEdits.statement("ks", shape, change(.update, "legs", [("eta", "09:00:00")], row("North", nil, "Ada"), shape))
        try require(guarded.hasSuffix(#"IF "eta" = null AND "note" = 'North'"#), "An edit of an empty column didn't also check one that holds a value: \(guarded)")
        let crew = change(.update, "legs", [("crew", "Bo")], row("North", nil, "Ada"), shape)
        let crewSql = try CqlEdits.statement("ks", shape, crew)
        try require(crewSql == #"UPDATE "ks"."legs" SET "crew" = 'Bo' WHERE "region" = 'west' AND "depot" = 'alpha' IF "crew" = 'Ada'"# &&
                    CqlEdits.reviewValues("Cassandra", shape, crew).contains("every row of the partition"), "A static-only edit didn't name just the partition: \(crewSql)")
        try refused("part of the primary key", "An edit of a key column") {
            _ = try CqlEdits.statement("ks", shape, change(.update, "legs", [("seq", "2")], row("North", nil, "Ada"), shape))
        }
        let remove = change(.delete, "legs", [], row("North", nil, "Ada"), shape)
        let removeSql = try CqlEdits.statement("ks", shape, remove)
        let bare = try CqlEdits.statement("ks", shape, change(.delete, "legs", [], row(nil, nil, "Ada"), shape))
        try require(removeSql == #"DELETE FROM "ks"."legs" WHERE "region" = 'west' AND "depot" = 'alpha' AND "day" = '2024-03-01' AND "seq" = 1 IF "eta" = null AND "note" = 'North'"# &&
                    bare.hasSuffix("IF EXISTS"), "The delete was wrong: \(removeSql)")
        let reviewed = CqlEdits.reviewValues("ScyllaDB", shape, edit)
        try require(reviewed == "Row: region = 'west', depot = 'alpha', day = '2024-03-01', seq = 1\neta = '08:30:00.000000000' → null\nnote = 'North' → 'North!'",
                    "The review's values were wrong: \(reviewed)")
        let removal = CqlEdits.reviewValues("ScyllaDB", shape, remove)
        let upsert = CqlEdits.reviewValues("ScyllaDB", shape, insert)
        let guidance = CqlEdits.guidance("Cassandra")
        try require(removal.contains("writing a tombstone") && upsert.contains("upsert") && guidance.contains("can't be atomic") && guidance.contains("tombstone"),
                    "The review wording was wrong.")
        let conflict = CqlEdits.conflict(shape, edit, 1, 3, now: "note = North!")
        try require(conflict == "Change 2 of 3 (Update on legs, region = 'west', depot = 'alpha', day = '2024-03-01', seq = 1) was not applied: the row changed or was deleted " +
                    "since it was staged (now note = North!). The change before it was written and stays written. 2 unapplied changes stay staged.",
                    "The conflict message was wrong: \(conflict)")
    }

    // MARK: Against cowboy_edits

    /// A plain driver session for resetting the fixture and reading back what was written.
    private final class Plain {
        private let cluster: OpaquePointer
        private let session: OpaquePointer

        init(host: String, port: Int) throws {
            guard let cluster = cass_cluster_new(), let session = cass_session_new() else { throw Failure("the CQL driver didn't start.") }
            self.cluster = cluster
            self.session = session
            cass_cluster_set_contact_points(cluster, host)
            cass_cluster_set_port(cluster, Int32(port))
            cass_cluster_set_protocol_version(cluster, 4)
            cass_cluster_set_whitelist_filtering(cluster, host)
            cass_cluster_set_credentials(cluster, "cowboy_writer", "cowboy-cql-writer")
            guard let pending = cass_session_connect_keyspace(session, cluster, "cowboy_edits") else { throw Failure("the writer couldn't connect.") }
            defer { cass_future_free(pending) }
            let code = cass_future_error_code(pending)
            if code != CASS_OK { throw Failure("the writer couldn't connect: " + String(cString: cass_error_desc(code))) }
        }

        deinit {
            if let closing = cass_session_close(session) {
                cass_future_wait(closing)
                cass_future_free(closing)
            }
            cass_session_free(session)
            cass_cluster_free(cluster)
        }

        /// Runs a statement; for a SELECT of one toJson() column, the first row's text, "null", or "no row".
        @discardableResult
        func run(_ cql: String, _ level: CassConsistency = CASS_CONSISTENCY_ONE) throws -> String {
            guard let statement = cass_statement_new(cql, 0) else { throw Failure("\(cql) couldn't be prepared.") }
            defer { cass_statement_free(statement) }
            cass_statement_set_consistency(statement, level)
            guard let pending = cass_session_execute(session, statement) else { throw Failure("\(cql) couldn't run.") }
            defer { cass_future_free(pending) }
            if cass_future_error_code(pending) != CASS_OK {
                var message: UnsafePointer<CChar>?
                var length = 0
                cass_future_error_message(pending, &message, &length)
                let detail = message.map { String(decoding: UnsafeRawBufferPointer(start: $0, count: length), as: UTF8.self) } ?? ""
                throw Failure("\(cql) failed: \(detail)")
            }
            guard let result = cass_future_get_result(pending) else { return "no row" }
            defer { cass_result_free(result) }
            guard cass_result_column_count(result) > 0, let row = cass_result_first_row(result), let value = cass_row_get_column(row, 0) else { return "no row" }
            if cass_value_is_null(value) == cass_true { return "null" }
            var chars: UnsafePointer<CChar>?
            var length = 0
            guard cass_value_get_string(value, &chars, &length) == CASS_OK, let chars else { return "?" }
            return String(decoding: UnsafeRawBufferPointer(start: chars, count: length), as: UTF8.self)
        }

        func json(_ column: String, _ table: String, _ condition: String) throws -> String {
            try run("SELECT toJson(\(column)) FROM \(table) WHERE \(condition)", CASS_CONSISTENCY_SERIAL)
        }

        /// The fixture's rows again: TRUNCATE (MODIFY allows it), then the rows of cql-edits.cql.
        func reset() throws {
            for table in ["parcels", "legs", "manifests", "tallies"] { try run("TRUNCATE \(table)", CASS_CONSISTENCY_ALL) }
            let rows = [
                "INSERT INTO parcels (id, label, weight, price, shipped, tag, fragile, ref, serial) VALUES (1, 'Saddle', 2.5, 19.99, '2024-03-01 10:15:30.125+0000', 0x00ff10, true, 5b6962dd-3f90-4c93-8f61-eabfb4a03e57, 12345678901234567890)",
                "INSERT INTO parcels (id, label, weight, price, tag) VALUES (2, 'Lasso', 0.1, 5.00, 0xcafe)",
                "INSERT INTO parcels (id, label) VALUES (3, 'O''Hara spurs')",
                "INSERT INTO legs (region, depot, day, seq, note, eta, crew) VALUES ('west', 'alpha', '2024-03-01', 1, 'North', '08:30:00', 'Ada')",
                "INSERT INTO legs (region, depot, day, seq, note) VALUES ('west', 'alpha', '2024-03-01', 2, 'North east')",
                "INSERT INTO legs (region, depot, day, seq, note) VALUES ('east', 'beta', '2024-03-02', 1, 'South')",
                "INSERT INTO manifests (id, tags, stops, counts, origin, dest, pair, history) VALUES ('m-1', {'cold', 'fragile'}, [3, 1, 2], {'boxes': 4, 'crates': 1}, " +
                    "{street: '1 Main St', city: 'Tombstone', zip: 85638}, {street: '2 Oak Ave', city: 'Dodge', zip: 67801}, (7, 'seven'), [{'a': 1}, {'b': 2}])",
                "INSERT INTO manifests (id, tags) VALUES ('m-2', {'loose'})",
                "UPDATE tallies SET visits = visits + 3 WHERE name = 'alpha'"
            ]
            for statement in rows { try run(statement) }
        }
    }

    /// The reader's address with another role and keyspace.
    private static func derive(_ reader: String, user: String?, password: String?, keyspace: String) -> String {
        guard var parts = URLComponents(string: reader) else { return reader }
        parts.path = "/" + keyspace
        if let user { parts.user = user; parts.password = password }
        return parts.string ?? reader
    }

    private static func keyOf(_ session: CqlWorkspace, _ table: String, column: String, value: String) throws -> [String] {
        let page = try session.read(.rows, source: table)
        try require(page.rows.rowKeys.count == page.rows.rows.count, "\(table) was browsed without its row keys.")
        guard let at = page.rows.columns.firstIndex(of: column),
              let index = page.rows.rows.indices.first(where: { !page.rows.isNull(row: $0, column: at) && page.rows.rows[$0][at] == value }) else {
            throw Failure("no row of \(table) has \(column) = \(value).")
        }
        return page.rows.rowKeys[index]
    }

    private static func stage(_ session: CqlWorkspace, _ table: EngineChanges.Table, _ kind: EngineChanges.Change.Kind, key: [String],
                              _ values: [(String, String?)]) throws -> EngineChanges.Change {
        let found = try session.originalRow(table, key: key)
        return EngineChanges.Change(table: table.name, kind: kind, values: values.map { EngineChanges.Value(name: $0.0, text: $0.1) },
                                    original: found.fields, key: found.key)
    }

    private static func original(_ change: EngineChanges.Change, _ name: String) -> String {
        guard let cell = change.originalValue(name) else { return "missing" }
        return CqlEdits.edited(cell) ?? "null"
    }

    static func live(_ reader: String) throws -> String {
        let writerAddress = derive(reader, user: "cowboy_writer", password: "cowboy-cql-writer", keyspace: "cowboy_edits")
        guard let parts = URLComponents(string: writerAddress), let host = parts.host else { throw Failure("the CQL fixture URI couldn't be read.") }
        let plain = try Plain(host: host, port: parts.port ?? 9042)
        try plain.reset()
        let session = try CqlWorkspace(writerAddress)
        try require(try session.discover().tables.map(\.name) == ["legs", "manifests", "parcels", "tallies"], "cowboy_edits is not the fixture's keyspace.")

        // What can be edited, and why not.
        let parcels = try session.editTable("parcels")
        let legs = try session.editTable("legs")
        let manifests = try session.editTable("manifests")
        let tallies = try session.editTable("tallies")
        let legKey: [String] = ["region", "depot", "day", "seq"]
        let legColumns: [String] = ["region", "depot", "day", "seq", "crew", "eta", "note"]
        try require(parcels.canChangeRows && parcels.key == ["id"], "parcels' key was read wrongly.")
        try require(parcels.column("id")?.nullable == false && parcels.column("serial")?.type == "varint", "parcels' columns were read wrongly.")
        try require(legs.key == legKey && legs.columns.map(\.name) == legColumns, "legs' key or columns were read wrongly.")
        try require(manifests.canInsert && manifests.column("origin")?.type == "frozen<address>", "manifests' columns were read wrongly.")
        try require(tallies.readOnly?.contains("counter table") == true && !tallies.canInsert, "The counter table was not refused: \(tallies.readOnly ?? "")")

        // Browsing keeps each row's key beside the grid, exactly, not in it.
        let browsed = try session.read(.rows, source: "legs")
        let northEastKey: [String] = ["'west'", "'alpha'", "'2024-03-01'", "2"]
        try require(browsed.rows.columns == legColumns && browsed.rows.rowKeys.count == 3 && browsed.rows.rowKeys.contains(northEastKey),
                    "Browsed rows did not carry their keys beside the grid: \(browsed.rows.rowKeys)")

        // A batch across three tables: an insert, edits whose originals are a timestamp with milliseconds, a varint, a
        // double, a UDT and collections (no false conflict), a static-only edit, an edit of empty columns, a delete.
        var batch = EngineChanges.Session()
        batch.enabled = true
        let bridle = EngineChanges.Change(table: "parcels", kind: .insert, values: [
            EngineChanges.Value(name: "id", text: "4"), EngineChanges.Value(name: "label", text: "Bridle"), EngineChanges.Value(name: "weight", text: "1.25"),
            EngineChanges.Value(name: "shipped", text: "2024-03-05 08:00:00.000+0000"), EngineChanges.Value(name: "tag", text: "0x0A0B")])
        try require(session.checkChange(bridle, table: parcels) == nil, "A whole insert was refused.")
        try batch.stage(bridle, in: parcels)
        let saddle = try stage(session, parcels, .update, key: try keyOf(session, "parcels", column: "label", value: "Saddle"),
                               [("serial", "1"), ("shipped", "2024-03-01 10:15:31.000+0000")])
        try require(original(saddle, "shipped") == "'2024-03-01 10:15:30.125+0000'" && original(saddle, "serial") == "12345678901234567890" &&
                    original(saddle, "weight") == "2.5" && original(saddle, "tag") == "0x00ff10" && original(saddle, "label") == "Saddle" && saddle.original[0].name == "id",
                    "The original row was not captured as exact literals: \(session.reviewOriginal(saddle, table: parcels))")
        try batch.stage(saddle, in: parcels)
        try refused("already has a pending change", "A second change to the same row") {
            var again = saddle
            again.values = [EngineChanges.Value(name: "label", text: "again")]
            try batch.stage(again, in: parcels)
        }
        try batch.stage(try stage(session, parcels, .update, key: try keyOf(session, "parcels", column: "label", value: "Lasso"), [("weight", "0.2"), ("price", "5.50")]), in: parcels)
        try batch.stage(try stage(session, legs, .update, key: try keyOf(session, "legs", column: "note", value: "North east"), [("note", "NE")]), in: legs)
        try batch.stage(try stage(session, legs, .update, key: try keyOf(session, "legs", column: "note", value: "North"), [("crew", "Bo")]), in: legs)
        try batch.stage(try stage(session, legs, .delete, key: try keyOf(session, "legs", column: "note", value: "South"), []), in: legs)
        let m1 = try stage(session, manifests, .update, key: try keyOf(session, "manifests", column: "id", value: "m-1"),
                           [("tags", "{'cold'}"), ("dest", "{street: '3 Elm', city: 'Abilene', zip: 67410}")])
        try require(original(m1, "dest") == "{street: '2 Oak Ave', city: 'Dodge', zip: 67801}" && original(m1, "pair") == "(7, 'seven')" &&
                    original(m1, "history") == "[{'a': 1}, {'b': 2}]" && original(m1, "counts") == "{'boxes': 4, 'crates': 1}",
                    "Collections, tuples and user-defined types were not captured as literals: \(session.reviewOriginal(m1, table: manifests))")
        try batch.stage(m1, in: manifests)
        try batch.stage(try stage(session, manifests, .update, key: try keyOf(session, "manifests", column: "id", value: "m-2"), [("dest", "{street: 'x', zip: 2}")]), in: manifests)
        try require(batch.summary == "8 pending changes · 1 insert · 6 edits · 1 delete · nothing has been written yet", "The summary line was wrong: \(batch.summary)")
        var plans: [String] = []
        for change in batch.changes {
            guard let table = batch.tables[change.table] else { throw Failure("\(change.table) was staged without its table.") }
            plans.append(try session.statements(change, table: table)[0].sql)
        }
        let expectedPlans: [(Int, String)] = [
            (0, #"INSERT INTO "cowboy_edits"."parcels" ("id", "label", "shipped", "tag", "weight") VALUES (4, 'Bridle', '2024-03-05 08:00:00.000+0000', 0x0a0b, 1.25) IF NOT EXISTS"#),
            (1, #"UPDATE "cowboy_edits"."parcels" SET "serial" = 1, "shipped" = '2024-03-01 10:15:31.000+0000' WHERE "id" = 1 IF "serial" = 12345678901234567890 AND "shipped" = '2024-03-01 10:15:30.125+0000'"#),
            (4, #"UPDATE "cowboy_edits"."legs" SET "crew" = 'Bo' WHERE "region" = 'west' AND "depot" = 'alpha' IF "crew" = 'Ada'"#),
            (5, #"DELETE FROM "cowboy_edits"."legs" WHERE "region" = 'east' AND "depot" = 'beta' AND "day" = '2024-03-02' AND "seq" = 1 IF "eta" = null AND "note" = 'South'"#),
            (7, #"UPDATE "cowboy_edits"."manifests" SET "dest" = {street: 'x', zip: 2} WHERE "id" = 'm-2' IF "dest" = null AND "tags" = {'loose'}"#)
        ]
        for (index, expected) in expectedPlans {
            try require(plans[index] == expected, "The reviewed statement \(index + 1) was not the one that runs: \(plans[index])")
        }
        try require(session.reviewValues(batch.changes[1], table: parcels).contains("serial = 12345678901234567890 → 1"), "The review's values were wrong.")
        try require(try plain.json("label", "parcels", "id = 4") == "no row", "Staging wrote to the database.")
        let outcome = session.apply(batch.changes)
        try require(outcome.failure == nil && outcome.applied == 8, "The batch was not applied: \(outcome.failure ?? "")")
        let price = try plain.json("price", "parcels", "id = 2")
        // ScyllaDB's toJson() drops a decimal's trailing zeros.
        try require(price == "5.50" || price == "5.5", "The applied batch wrote price \(price).")
        let written: [(String, String, String, String)] = [
            ("label", "parcels", "id = 4", "\"Bridle\""), ("tag", "parcels", "id = 4", "\"0x0a0b\""), ("serial", "parcels", "id = 1", "1"),
            ("shipped", "parcels", "id = 1", "\"2024-03-01 10:15:31.000Z\""), ("weight", "parcels", "id = 2", "0.2"),
            ("note", "legs", "region = 'west' AND depot = 'alpha' AND day = '2024-03-01' AND seq = 2", "\"NE\""),
            ("crew", "legs", "region = 'west' AND depot = 'alpha'", "\"Bo\""),
            ("note", "legs", "region = 'east' AND depot = 'beta' AND day = '2024-03-02' AND seq = 1", "no row"),
            ("tags", "manifests", "id = 'm-1'", "[\"cold\"]"), ("dest", "manifests", "id = 'm-1'", #"{"street": "3 Elm", "city": "Abilene", "zip": 67410}"#),
            ("dest", "manifests", "id = 'm-2'", #"{"street": "x", "city": null, "zip": 2}"#)
        ]
        for (column, table, condition, expected) in written {
            let actual = try plain.json(column, table, condition)
            try require(actual == expected, "The applied batch wrote \(table).\(column) = \(actual), not \(expected).")
        }

        // Conflict: the second of three changes meets a row that changed since staging. The first stays written, the
        // second and third are not applied and stay staged.
        let conflicted = [
            try stage(session, parcels, .update, key: try keyOf(session, "parcels", column: "label", value: "O'Hara spurs"), [("fragile", "false")]),
            try stage(session, parcels, .update, key: try keyOf(session, "parcels", column: "label", value: "Lasso"), [("label", "Lariat")]),
            try stage(session, manifests, .delete, key: try keyOf(session, "manifests", column: "id", value: "m-1"), [])
        ]
        try plain.run("UPDATE parcels SET label = 'Lasso!' WHERE id = 2")
        let stopped = session.apply(conflicted)
        let message = stopped.failure ?? ""
        try require(stopped.applied == 1 &&
                    message.hasPrefix("Change 2 of 3 (Update on parcels, id = 2) was not applied: the row changed or was deleted since it was staged (now label = Lasso!).") &&
                    message.hasSuffix("The change before it was written and stays written. 2 unapplied changes stay staged."), "The conflict message was wrong: \(message)")
        let fragile = try plain.json("fragile", "parcels", "id = 3")
        let label = try plain.json("label", "parcels", "id = 2")
        let manifest = try plain.json("id", "manifests", "id = 'm-1'")
        try require(fragile == "false" && label == "\"Lasso!\"" && manifest == "\"m-1\"", "The conflicting batch wrote past its conflict, or not the change before it.")
        // An insert whose key exists, and a delete of a row someone changed.
        let twin = EngineChanges.Change(table: "parcels", kind: .insert, values: [EngineChanges.Value(name: "id", text: "4"), EngineChanges.Value(name: "label", text: "Twin")])
        let taken = session.apply([twin])
        try require(taken.applied == 0 && taken.failure?.contains("a row with this key already exists") == true && taken.failure?.contains("Nothing was written.") == true,
                    "The existing-key insert message was wrong: \(taken.failure ?? "")")
        try plain.run("UPDATE manifests SET stops = [9] WHERE id = 'm-1'")
        let gone = session.apply([conflicted[2]])
        let kept = try plain.json("id", "manifests", "id = 'm-1'")
        try require(gone.applied == 0 && gone.failure?.contains("(now ") == true && gone.failure?.contains("stops = [9]") == true && kept == "\"m-1\"",
                    "A delete of a changed row was not refused: \(gone.failure ?? "")")

        // The reader can read the row but not write it: the permission message, nothing written.
        let readerSession = try CqlWorkspace(derive(reader, user: nil, password: nil, keyspace: "cowboy_edits"))
        let readerParcels = try readerSession.editTable("parcels")
        let denied = try stage(readerSession, readerParcels, .update, key: try keyOf(readerSession, "parcels", column: "label", value: "Bridle"), [("label", "Mine")])
        let refusedApply = readerSession.apply([denied])
        let untouched = try plain.json("label", "parcels", "id = 4")
        try require(refusedApply.applied == 0 && refusedApply.failure?.hasPrefix("This account can't write to the table parcels") == true &&
                    refusedApply.failure?.contains("Nothing was written.") == true && untouched == "\"Bridle\"",
                    "The reader's batch was not refused with the permission message: \(refusedApply.failure ?? "")")

        try plain.reset()
        return "reviewed row edits"
    }
}
