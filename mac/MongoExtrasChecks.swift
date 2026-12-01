import CMongo
import Foundation

/// Checks for MongoExtras.swift, run by `--check-mongo` from MongoWorkspace.check: fixed input first, then the
/// cowboy_extras fixture (.github/fixtures/mongo-extras.js) on the fixture server.
enum MongoExtrasChecks {
    static func require(_ condition: Bool, _ message: @autoclosure () -> String) throws {
        if !condition { throw MongoWorkspace.Failure(message()) }
    }

    static func parsed(_ json: String) throws -> MongoValue {
        guard let document = cowboy_bson_parse(json, json.utf8.count) else { throw MongoWorkspace.Failure("Bad check JSON: \(json)") }
        defer { cowboy_bson_destroy(document) }
        return MongoValue.document(document)
    }

    static func pure() throws {
        // Change stream events: operation, key, time and changed fields; newest first and bounded.
        let update = MongoChanges.read(try parsed(#"{"operationType":"update","documentKey":{"_id":"c1"},"wallTime":{"$date":"2025-01-01T00:00:05Z"},"updateDescription":{"updatedFields":{"qty":2,"status":"packed"},"removedFields":["note"]}}"#))
        let insert = MongoChanges.read(try parsed(#"{"operationType":"insert","documentKey":{"_id":{"$oid":"64f000000000000000000009"}},"fullDocument":{"_id":{"$oid":"64f000000000000000000009"},"qty":1,"note":"x"}}"#))
        try require(update.operation == "update" && update.key == "c1" && update.changed == "qty, status; removed note" &&
                    update.time.map(MongoText.time) == "2025-01-01 00:00:05Z" && insert.operation == "insert" &&
                    insert.key == "64f000000000000000000009" && insert.changed == "qty, note" && insert.time == nil,
                    "MongoDB change events were read wrongly: \(update) / \(insert)")
        var kept: [MongoChanges.Event] = []
        MongoChanges.keep(&kept, (0..<250).map { MongoChanges.Event(operation: "insert", key: String($0), time: nil, changed: "") })
        let keptReport = MongoChanges.report(collection: "dispatch", events: kept, status: "Watching", since: nil, note: "")
        try require(kept.count == MongoChanges.kept && kept.first?.key == "249" && kept.last?.key == "50" &&
                    keptReport.facts.contains { $0.name == "Events shown" && $0.value.contains("newest 200") },
                    "The MongoDB change stream must keep the newest 200 events, newest first.")
        let standalone = MongoChanges.report(collection: "dispatch", events: [], status: "Needs a replica set", since: nil, note: MongoChanges.needsReplicaSet)
        try require(standalone.figure == nil && standalone.caption == MongoChanges.needsReplicaSet && MongoChanges.standalone(40573, ""),
                    "A standalone server's change stream report must say what it needs.")
        // Validation as a form: required fields, types, enums, bounds, patterns, nested properties and array items.
        let form = MongoValidation.fields(try parsed(#"{"bsonType":"object","required":["a"],"properties":{"a":{"bsonType":["int","long"],"minimum":1,"description":"Count"},"b":{"enum":["x",2]},"c":{"bsonType":"object","additionalProperties":false,"properties":{"d":{"bsonType":"string","pattern":"^z"}}},"e":{"bsonType":"array","items":{"bsonType":"object","required":["f"],"properties":{"f":{"type":"number","exclusiveMaximum":true,"maximum":9.5}}}}}}"#))
        try require(form.map(\.field) == ["a", "b", "c", "c.d", "e", "e[]", "e[].f"] && form[0].required && form[0].type == "int, long" &&
                    form[0].rules == "minimum 1" && form[0].description == "Count" && form[1].type == "enum" && form[1].rules == "one of x, 2" &&
                    form[2].rules == "no other fields" && form[3].rules == "pattern ^z" && form[6].required && form[6].type == "number" &&
                    form[6].rules == "maximum 9.5 · exclusiveMaximum true", "The MongoDB validation form was wrong: \(form.map(\.rules))")
        let operatorsOnly = MongoValidation.report(MongoValidation.Reading(collection: "c", validator: try parsed(#"{"qty":{"$gte":0}}"#), level: "", action: ""))
        let none = MongoValidation.report(MongoValidation.Reading(collection: "c", validator: nil, level: "", action: ""))
        try require(operatorsOnly.facts.contains { $0.name == "Rules from" && $0.value == "Query operators" } &&
                    operatorsOnly.sections.contains { $0.title == "Query operators" && $0.table.rows.count == 1 } &&
                    operatorsOnly.sections.last?.title == "Raw" && none.facts.contains { $0.name == "Validator" && $0.value == "None" },
                    "A MongoDB validator without $jsonSchema, or no validator, was described wrongly.")
        // GridFS: buckets need both collections; previews know images by their first bytes.
        try require(MongoGridFs.buckets(["fs.files", "fs.chunks", "lonely.files", "docs.chunks"]) == ["fs"] &&
                    MongoGridFs.kind(Data([0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0]), truncated: false) == "png" &&
                    MongoGridFs.kind(Data([0xFF, 0xD8, 0xFF, 0xE0]), truncated: false) == "jpeg" &&
                    MongoGridFs.kind(Data("GIF89a..".utf8), truncated: false) == "gif" &&
                    MongoGridFs.kind(Data("RIFF\0\0\0\0WEBPVP8 ".utf8), truncated: false) == "webp" &&
                    MongoGridFs.kind(Data("plain text".utf8), truncated: false) == "text" && MongoGridFs.kind(Data([0x61, 0, 0x62]), truncated: false) == "binary" &&
                    MongoGridFs.kind(Data([0x61, 0xC3]), truncated: true) == "text" && MongoGridFs.kind(Data([0x61, 0xC3]), truncated: false) == "binary",
                    "GridFS bucket or preview detection failed.")
        // Time series chart: a line per series, dots with tooltips, and value and time labels.
        var points: [MongoTimeSeries.Point] = []
        for i in 0..<4 {
            for series in ["a", "b"] {
                points.append(MongoTimeSeries.Point(time: 1_735_689_600_000 + Int64(i) * 300_000, series: series,
                                                    values: [(name: "v", value: Double(i) + (series == "b" ? 10 : 0))]))
            }
        }
        let chart = MongoTimeSeries.chart(points, measure: "v")
        try require(chart.marks.filter { $0.kind == "Dot" }.count == 8 && chart.marks.filter { $0.kind == "Line" && $0.role.hasPrefix("series:") }.count == 6 &&
                    chart.marks.contains { $0.tip == "b · 2025-01-01 00:15:00Z · v 13" } && chart.marks.contains { $0.text == "00:15" } &&
                    chart.marks.contains { $0.text == "13" } && MongoText.duration(86400) == "1 day" && MongoText.duration(90) == "90 seconds" &&
                    MongoText.number(12.50) == "12.5", "The MongoDB time series chart was drawn wrongly.")
    }

    static func live(_ session: MongoWorkspace, uri: String) throws {
        let extras = try MongoWorkspace(address: uri, database: "cowboy_extras")
        let series = try extras.timeSeries(collection: "readings", measure: "temp")
        let seriesReport = MongoTimeSeries.report(series)
        try require(series.current?.timeField == "ts" && series.current?.metaField == "sensor" && series.current?.granularity == "minutes" &&
                    series.current?.bucketMaxSpanSeconds == 86400 && series.points.count == 36 && series.measures.sorted() == ["humidity", "temp"] &&
                    series.measure == "temp" && Set(series.points.map(\.series)) == ["east", "north", "south"] &&
                    (series.points.first?.time ?? 0) < (series.points.last?.time ?? 0) &&
                    seriesReport.figure?.marks.filter({ $0.kind == "Dot" }).count == 36 &&
                    seriesReport.figure?.marks.contains(where: { $0.tip == "north · 2025-01-01 00:55:00Z · temp 25.5" }) == true &&
                    seriesReport.facts.contains { $0.name == "Bucket span" && $0.value == "1 day" } && seriesReport.sections.first?.table.rows.count == 36,
                    "The MongoDB time series reading was wrong: \(series.points.count) \(series.measures)")
        let humidity = try extras.timeSeries(collection: "readings", measure: "humidity")
        let notSeries = try extras.timeSeries(collection: "crates", measure: "")
        try require(humidity.measure == "humidity" && notSeries.current == nil && notSeries.all.map(\.name) == ["readings"] &&
                    MongoTimeSeries.report(notSeries).figure == nil && (try session.timeSeries(collection: "shipments", measure: "")).all.isEmpty,
                    "MongoDB time series detection failed.")
        let rules = try extras.validationRules(collection: "crates")
        let rulesReport = MongoValidation.report(rules)
        let rows = rulesReport.sections.first?.table.rows.map { $0.joined(separator: "|") } ?? []
        let expected = ["sku|Yes|string|pattern ^CR-[0-9]{4}$|Crate code", "weight|Yes|double, int|minimum 0 · maximum 500|",
                        "status||enum|one of packed, shipped, returned|", "dims||object||", "dims.w|Yes|int|minimum 1|", "dims.h||int||",
                        "tags||array|maxItems 5|", "tags[]||string|minLength 2|"]
        let shipments = MongoValidation.report(try session.validationRules(collection: "shipments"))
        try require(rules.level == "strict" && rules.action == "error" && rows == expected &&
                    rulesReport.facts.contains { $0.name == "Required fields" && $0.value == "sku, weight" } &&
                    (rulesReport.sections.last?.table.rows.count ?? 0) > 10 &&
                    shipments.facts.contains { $0.name == "Validation action" && $0.value == "warn" } &&
                    (try session.validationRules(collection: "archive")).validator == nil,
                    "The MongoDB validation form was wrong: \(rows)")
        try require(try extras.gridFsBuckets() == ["manifests"] && (try session.gridFsBuckets()).isEmpty, "GridFS buckets were found wrongly.")
        let files = try extras.gridFsFiles(bucket: "manifests")
        try require(files.map(\.name) == ["long.log", "blob.bin", "pixel.png", "notes.txt"] && files[3].contentType == "text/plain" &&
                    files[3].chunkSize == 32 && files[3].chunks == 3 && files[2].contentType == "image/png" && files[0].length == 70000,
                    "GridFS files were listed wrongly: \(files.map(\.name))")
        let notes = try extras.gridFsPreview(bucket: "manifests", file: files[3])
        let pixel = try extras.gridFsPreview(bucket: "manifests", file: files[2])
        let blob = try extras.gridFsPreview(bucket: "manifests", file: files[1])
        let log = try extras.gridFsPreview(bucket: "manifests", file: files[0])
        let read = try extras.gridFs(bucket: "", near: "", chosen: files[3].filter)
        let blobReport = MongoGridFs.report(bucket: "manifests", buckets: ["manifests"], files: files, chosen: files[1], preview: blob)
        try require(notes.kind == "text" && !notes.truncated && String(decoding: notes.bytes, as: UTF8.self).hasPrefix("Crate manifest\nCR-0001") &&
                    Int64(notes.bytes.count) == files[3].length && pixel.kind == "png" && !pixel.truncated && Int64(pixel.bytes.count) == files[2].length &&
                    blob.kind == "binary" && blob.bytes.count == 16 && log.kind == "text" && log.truncated && log.bytes.count == MongoGridFs.textBytes &&
                    read.bucket == "manifests" && read.preview?.kind == "text" && read.report.sections.first?.title == "Preview" &&
                    read.report.sections.first?.table.rows.count == 5 && read.report.figure?.marks.contains(where: { $0.key == "3" }) == true &&
                    blobReport.sections.first?.table.rows.first?[1] == "00 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f",
                    "GridFS previews were wrong: \(notes.kind) \(pixel.kind) \(blob.kind) \(log.kind) \(log.bytes.count)")
        // Index health: the read below uses by_city; nothing uses by_zip. The main fixture's reader lacks indexStats.
        _ = try extras.read(collection: "stops", query: #"{"city":"Leeds"}"#, mode: .find)
        let health = try extras.indexHealth(collection: "stops")
        let healthReport = MongoIndexHealth.report(health)
        func index(_ name: String) -> MongoIndexHealth.Index? { health.indexes.first { $0.name == name } }
        try require(health.usageNote.isEmpty && health.sizeNote.isEmpty && (health.totalSize ?? 0) > 0 && health.indexes.count == 3 &&
                    (index("by_city")?.uses ?? 0) >= 1 && index("by_zip")?.uses == 0 && (index("by_zip")?.size ?? 0) > 0 &&
                    index("by_zip")?.since != nil && index("by_city")?.keys == #"{ "city" : 1 }"# &&
                    healthReport.facts.contains { $0.name == "Unused" && $0.value == "by_zip" } &&
                    healthReport.figure?.marks.contains(where: { $0.role == "warn" && $0.key == "by_zip" }) == true,
                    "MongoDB index health was wrong: \(health.indexes)")
        let limited = try session.indexHealth(collection: "shipments")
        let limitedReport = MongoIndexHealth.report(limited)
        try require(limited.usageNote == MongoIndexHealth.usageNeedsPrivilege && limited.indexes.allSatisfy { ($0.size ?? 0) > 0 } &&
                    limitedReport.facts.contains { $0.name == "Index usage" } && !limitedReport.facts.contains { $0.name == "Unused" },
                    "MongoDB index health must say what index usage needs when the account can't read it.")
        // Change streams: a standalone server says it needs a replica set, and the sheet's watcher reports it.
        let note = try extras.changeStreamNote()
        if !note.isEmpty {
            do {
                _ = try MongoChangeStream(session: extras, collection: "dispatch")
                throw MongoWorkspace.Failure("A standalone MongoDB server opened a change stream.")
            } catch let error as MongoWorkspace.Failure where error.errorDescription == MongoChanges.needsReplicaSet {}
            let watched = try MongoChangeWatcher().read(extras, collection: "dispatch", wanted: true)
            try require(!watched.watching && watched.unavailable && watched.report.caption == MongoChanges.needsReplicaSet,
                        "The change stream sheet must say a standalone server needs a replica set.")
        }
        print("MongoDB time series, validation form, GridFS and index health checks passed" + (note.isEmpty ? "." : " (change streams need a replica set here)."))
        // On a replica set (Atlas local), the stream opens and reads; the harness that writes lives outside the app.
        if let replica = ProcessInfo.processInfo.environment["DBCOWBOY_MONGO_SEARCH_URI"], !replica.isEmpty {
            let watching = try MongoWorkspace(address: replica, database: "cowboy_extras")
            try require(try watching.changeStreamNote().isEmpty, "A replica set member must offer change streams.")
            let stream = try MongoChangeStream(session: watching, collection: "dispatch")
            _ = try stream.next()
            print("MongoDB change stream opened on the replica set.")
        }
    }
}
