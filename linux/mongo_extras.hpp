#pragma once

#include "figures.hpp"
#include "mongo_workspace.hpp"

#include <gio/gio.h>
#include <glib.h>
#include <mongoc/mongoc.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// The MongoDB views beyond schema and search (README, MongoDB views): change stream, time series, validation rules,
// GridFS and index health. Each only reads: a change stream, listCollections, find, $collStats and $indexStats.

// A BSON value with its fields in their stored order.
struct MongoValue {
    enum class Kind { document, array, string, objectId, int32, int64, decimal, number, boolean, date, null, binary, timestamp, other };
    Kind kind = Kind::null;
    std::string text;  // a string, an ObjectId's hex, a decimal, binary bytes, or other values as relaxed JSON
    double number = 0;
    int64_t integer = 0;  // int32 and int64 values, a date's milliseconds, a timestamp's seconds
    bool flag = false;
    std::vector<std::pair<std::string, MongoValue>> members;

    const MongoValue* get(std::string_view name) const {
        for (const auto& [key, value] : members) if (key == name) return &value;
        return nullptr;
    }
    bool isDocument() const { return kind == Kind::document; }
    bool isArray() const { return kind == Kind::array; }
    bool isString() const { return kind == Kind::string; }
    bool isNumber() const { return kind == Kind::int32 || kind == Kind::int64 || kind == Kind::number || kind == Kind::decimal; }
    double toDouble() const { return kind == Kind::int32 || kind == Kind::int64 ? static_cast<double>(integer) : number; }
    std::string string(std::string_view name) const { auto value = get(name); return value && value->isString() ? value->text : ""; }
    std::optional<long long> whole(std::string_view name) const {
        auto value = get(name);
        return value && value->isNumber() ? std::optional<long long>(std::llround(value->toDouble())) : std::nullopt;
    }

    static MongoValue read(const bson_iter_t& at) {
        MongoValue value;
        switch (bson_iter_type(&at)) {
        case BSON_TYPE_DOCUMENT:
        case BSON_TYPE_ARRAY: {
            value.kind = bson_iter_type(&at) == BSON_TYPE_DOCUMENT ? Kind::document : Kind::array;
            bson_iter_t child;
            if (bson_iter_recurse(&at, &child))
                while (bson_iter_next(&child)) value.members.emplace_back(bson_iter_key(&child), read(child));
            break;
        }
        case BSON_TYPE_UTF8: {
            uint32_t length = 0;
            const char* text = bson_iter_utf8(&at, &length);
            value.kind = Kind::string;
            value.text.assign(text, length);
            break;
        }
        case BSON_TYPE_OID: {
            char hex[25];
            bson_oid_to_string(bson_iter_oid(&at), hex);
            value.kind = Kind::objectId;
            value.text = hex;
            break;
        }
        case BSON_TYPE_INT32: value.kind = Kind::int32; value.integer = bson_iter_int32(&at); break;
        case BSON_TYPE_INT64: value.kind = Kind::int64; value.integer = bson_iter_int64(&at); break;
        case BSON_TYPE_DOUBLE: value.kind = Kind::number; value.number = bson_iter_double(&at); break;
        case BSON_TYPE_DECIMAL128: {
            bson_decimal128_t decimal;
            char text[BSON_DECIMAL128_STRING];
            bson_iter_decimal128(&at, &decimal);
            bson_decimal128_to_string(&decimal, text);
            value.kind = Kind::decimal;
            value.text = text;
            value.number = g_ascii_strtod(text, nullptr);
            break;
        }
        case BSON_TYPE_BOOL: value.kind = Kind::boolean; value.flag = bson_iter_bool(&at); break;
        case BSON_TYPE_DATE_TIME: value.kind = Kind::date; value.integer = bson_iter_date_time(&at); break;
        case BSON_TYPE_NULL: value.kind = Kind::null; break;
        case BSON_TYPE_BINARY: {
            bson_subtype_t subtype;
            uint32_t length = 0;
            const uint8_t* data = nullptr;
            bson_iter_binary(&at, &subtype, &length, &data);
            value.kind = Kind::binary;
            if (data) value.text.assign(reinterpret_cast<const char*>(data), length);
            break;
        }
        case BSON_TYPE_TIMESTAMP: {
            uint32_t seconds = 0, increment = 0;
            bson_iter_timestamp(&at, &seconds, &increment);
            value.kind = Kind::timestamp;
            value.integer = seconds;
            break;
        }
        default: {
            bson_t one = BSON_INITIALIZER;
            bson_append_iter(&one, "v", 1, &at);
            std::unique_ptr<char, decltype(&bson_free)> json(bson_as_relaxed_extended_json(&one, nullptr), bson_free);
            bson_destroy(&one);
            std::string text = json ? json.get() : "";
            const auto colon = text.find(':'), end = text.rfind('}');
            value.kind = Kind::other;
            if (colon != std::string::npos && end != std::string::npos && end > colon) {
                text = text.substr(colon + 1, end - colon - 1);
                const auto first = text.find_first_not_of(' '), last = text.find_last_not_of(' ');
                value.text = first == std::string::npos ? "" : text.substr(first, last - first + 1);
            }
        }
        }
        return value;
    }

    static MongoValue document(const bson_t* bson) {
        MongoValue value;
        value.kind = Kind::document;
        bson_iter_t at;
        if (bson && bson_iter_init(&at, bson))
            while (bson_iter_next(&at)) value.members.emplace_back(bson_iter_key(&at), read(at));
        return value;
    }
};

namespace MongoText {
// A number with at most three decimals and no trailing zeros: 12, 12.5, 0.333.
inline std::string number(double value) {
    if (!std::isfinite(value)) return std::isnan(value) ? "NaN" : value > 0 ? "Infinity" : "-Infinity";
    auto text = Figures::format("%.3f", std::round(value * 1000) / 1000);
    if (text.find('.') != std::string::npos) {
        while (text.back() == '0') text.pop_back();
        if (text.back() == '.') text.pop_back();
    }
    return text == "-0" ? "0" : text;
}

// A count with thousands separators: 1,000.
inline std::string count(long long value) {
    auto digits = std::to_string(value < 0 ? -value : value);
    for (int at = static_cast<int>(digits.size()) - 3; at > 0; at -= 3) digits.insert(static_cast<size_t>(at), ",");
    return (value < 0 ? "-" : "") + digits;
}

inline std::string formatTime(int64_t milliseconds, const char* pattern) {
    const auto seconds = milliseconds >= 0 ? milliseconds / 1000 : (milliseconds - 999) / 1000;
    std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> at(g_date_time_new_from_unix_utc(seconds), g_date_time_unref);
    if (!at) return "";
    std::unique_ptr<char, decltype(&g_free)> text(g_date_time_format(at.get(), pattern), g_free);
    return text ? text.get() : "";
}

// A UTC time as 2025-01-01 00:05:00Z.
inline std::string time(int64_t milliseconds) { return formatTime(milliseconds, "%Y-%m-%d %H:%M:%SZ"); }

inline std::string plural(long long count, const char* unit) { return MongoText::count(count) + " " + unit + (count == 1 ? "" : "s"); }

// "1 day", "6 hours", "90 seconds" from a count of seconds.
inline std::string duration(long long seconds) {
    if (seconds > 0 && seconds % 86400 == 0) return plural(seconds / 86400, "day");
    if (seconds > 0 && seconds % 3600 == 0) return plural(seconds / 3600, "hour");
    if (seconds > 0 && seconds % 60 == 0) return plural(seconds / 60, "minute");
    return plural(seconds, "second");
}

inline std::string quoted(const std::string& text) { return MongoSearch::quote(text); }

// Compact relaxed Extended JSON, written the way the MongoDB drivers write it: { "city" : 1 }.
inline std::string json(const MongoValue& value) {
    using Kind = MongoValue::Kind;
    switch (value.kind) {
    case Kind::document:
    case Kind::array: {
        if (value.members.empty()) return value.isDocument() ? "{ }" : "[ ]";
        std::string text = value.isDocument() ? "{ " : "[ ";
        for (size_t i = 0; i < value.members.size(); ++i) {
            if (i) text += ", ";
            if (value.isDocument()) text += quoted(value.members[i].first) + " : ";
            text += json(value.members[i].second);
        }
        return text + (value.isDocument() ? " }" : " ]");
    }
    case Kind::string: return quoted(value.text);
    case Kind::objectId: return "{ \"$oid\" : \"" + value.text + "\" }";
    case Kind::int32:
    case Kind::int64: return std::to_string(value.integer);
    case Kind::number: return number(value.number);
    case Kind::decimal: return "{ \"$numberDecimal\" : \"" + value.text + "\" }";
    case Kind::boolean: return value.flag ? "true" : "false";
    case Kind::date: return "{ \"$date\" : \"" + formatTime(value.integer, "%Y-%m-%dT%H:%M:%SZ") + "\" }";
    case Kind::null: return "null";
    case Kind::binary: {
        std::unique_ptr<char, decltype(&g_free)> encoded(g_base64_encode(reinterpret_cast<const guchar*>(value.text.data()), value.text.size()), g_free);
        return std::string("{ \"$binary\" : { \"base64\" : \"") + encoded.get() + "\", \"subType\" : \"00\" } }";
    }
    case Kind::timestamp: return "{ \"$timestamp\" : { \"t\" : " + std::to_string(value.integer) + ", \"i\" : 0 } }";
    case Kind::other: return value.text;
    }
    return "";
}

// The same JSON, indented two spaces a level, one line per entry.
inline void pretty(const MongoValue& value, int depth, std::vector<std::string>& lines, const std::string& lead) {
    const std::string indent(static_cast<size_t>(depth) * 2, ' ');
    if ((value.isDocument() || value.isArray()) && !value.members.empty()) {
        lines.push_back(indent + lead + (value.isDocument() ? "{" : "["));
        for (size_t i = 0; i < value.members.size(); ++i) {
            const auto before = lines.size();
            pretty(value.members[i].second, depth + 1, lines, value.isDocument() ? quoted(value.members[i].first) + " : " : "");
            if (i + 1 < value.members.size() && lines.size() > before) lines.back() += ",";
        }
        lines.push_back(indent + (value.isDocument() ? "}" : "]"));
    } else {
        lines.push_back(indent + lead + json(value));
    }
}

// A value as people read it: strings bare, numbers plainly, ObjectIds as hex, dates as UTC, the rest as relaxed JSON.
inline std::string show(const MongoValue& value) {
    using Kind = MongoValue::Kind;
    switch (value.kind) {
    case Kind::string:
    case Kind::objectId:
    case Kind::decimal: return value.text;
    case Kind::int32:
    case Kind::int64: return std::to_string(value.integer);
    case Kind::number: return number(value.number);
    case Kind::boolean: return value.flag ? "true" : "false";
    case Kind::date: return time(value.integer);
    case Kind::null: return "null";
    default: return json(value);
    }
}

inline std::string join(const std::vector<std::string>& parts, const char* separator) {
    std::string text;
    for (size_t i = 0; i < parts.size(); ++i) text += (i ? separator : "") + parts[i];
    return text;
}

inline std::string orIfEmpty(const std::string& text, const std::string& fallback) { return text.empty() ? fallback : text; }

using Collection = std::unique_ptr<mongoc_collection_t, decltype(&mongoc_collection_destroy)>;
using Cursor = std::unique_ptr<mongoc_cursor_t, decltype(&mongoc_cursor_destroy)>;

inline Collection collection(const MongoWorkspace& workspace, const std::string& name) {
    return Collection(mongoc_database_get_collection(workspace.databaseHandle(), name.c_str()), mongoc_collection_destroy);
}

inline void stopIfCancelled(GCancellable* cancel) {
    if (cancel && g_cancellable_is_cancelled(cancel)) throw std::runtime_error("MongoDB operation stopped.");
}

// Every document a cursor returns, up to a limit; the cursor's error code (0 when none) and message.
struct Read { std::vector<MongoValue> documents; uint32_t code = 0; std::string error; };
inline Read drain(mongoc_cursor_t* cursor, size_t limit, GCancellable* cancel) {
    Read result;
    const bson_t* document = nullptr;
    while (result.documents.size() < limit) {
        stopIfCancelled(cancel);
        if (!mongoc_cursor_next(cursor, &document)) break;
        result.documents.push_back(MongoValue::document(document));
    }
    bson_error_t error{};
    if (mongoc_cursor_error(cursor, &error)) { result.code = error.code ? error.code : 1; result.error = error.message; }
    return result;
}

inline Read aggregate(const MongoWorkspace& workspace, const std::string& name, const bson_t* pipeline, size_t limit, GCancellable* cancel) {
    auto handle = collection(workspace, name);
    bson_t options = BSON_INITIALIZER;
    BSON_APPEND_INT32(&options, "maxTimeMS", 15000);
    BSON_APPEND_INT32(&options, "batchSize", 500);
    Cursor cursor(mongoc_collection_aggregate(handle.get(), MONGOC_QUERY_NONE, pipeline, &options, nullptr), mongoc_cursor_destroy);
    bson_destroy(&options);
    return drain(cursor.get(), limit, cancel);
}

inline Read aggregateJson(const MongoWorkspace& workspace, const std::string& name, const std::string& json, size_t limit, GCancellable* cancel) {
    std::unique_ptr<bson_t, decltype(&bson_destroy)> pipeline(bson_new_from_json(reinterpret_cast<const uint8_t*>(json.data()), static_cast<ssize_t>(json.size()), nullptr), bson_destroy);
    if (!pipeline) throw std::logic_error("A built pipeline was not valid JSON.");
    return aggregate(workspace, name, pipeline.get(), limit, cancel);
}

// listCollections with a filter given as JSON, as ordered values.
inline std::vector<MongoValue> catalog(const MongoWorkspace& workspace, const std::string& filter, GCancellable* cancel) {
    std::unique_ptr<bson_t, decltype(&bson_destroy)> options(bson_new_from_json(reinterpret_cast<const uint8_t*>(("{\"filter\": " + filter + ", \"maxTimeMS\": 10000}").c_str()), -1, nullptr), bson_destroy);
    if (!options) throw std::logic_error("A built listCollections filter was not valid JSON.");
    Cursor cursor(mongoc_database_find_collections_with_opts(workspace.databaseHandle(), options.get()), mongoc_cursor_destroy);
    auto found = drain(cursor.get(), 10000, cancel);
    if (found.code) throw std::runtime_error("MongoDB could not list collections (code " + std::to_string(found.code) + ").");
    return found.documents;
}

// A collection name that exists and isn't a view, or a plain error.
inline void requireCollection(const MongoWorkspace& workspace, const std::string& name, const char* message, GCancellable* cancel) {
    if (name.empty() || name.find('\0') != std::string::npos || workspace.isView(name, cancel)) throw std::invalid_argument(message);
}
}  // namespace MongoText

// The change stream view (README, MongoDB change stream): inserts, updates, replaces and deletes on one collection as
// they happen, newest first and bounded. A change stream only reads; it needs a replica set or a sharded cluster.
namespace MongoChanges {
constexpr size_t kept = 200;
inline const std::string needsReplicaSet =
    "Change streams need a replica set or a sharded cluster. This server is a standalone mongod, so it has no change stream to watch.";

struct Event { std::string operation, key; std::optional<int64_t> time; std::string changed; };

inline bool standalone(uint32_t code, const std::string& message) {
    return code == 40573 || message.find("only supported on replica sets") != std::string::npos;
}

inline Event read(const MongoValue& change) {
    Event event;
    event.operation = MongoText::orIfEmpty(change.string("operationType"), "unknown");
    if (auto key = change.get("documentKey"); key && key->isDocument()) {
        auto id = key->get("_id");
        event.key = id ? MongoText::show(*id) : MongoText::json(*key);
    }
    if (auto wall = change.get("wallTime"); wall && wall->kind == MongoValue::Kind::date) event.time = wall->integer;
    else if (auto cluster = change.get("clusterTime"); cluster && cluster->kind == MongoValue::Kind::timestamp) event.time = cluster->integer * 1000;
    std::vector<std::string> parts;
    if (auto update = change.get("updateDescription"); update && update->isDocument()) {
        if (auto fields = update->get("updatedFields"); fields && fields->isDocument() && !fields->members.empty()) {
            std::vector<std::string> names;
            for (const auto& [name, value] : fields->members) names.push_back(name);
            parts.push_back(MongoText::join(names, ", "));
        }
        if (auto removed = update->get("removedFields"); removed && removed->isArray() && !removed->members.empty()) {
            std::vector<std::string> names;
            for (const auto& [index, value] : removed->members) names.push_back(MongoText::show(value));
            parts.push_back("removed " + MongoText::join(names, ", "));
        }
        if (auto truncated = update->get("truncatedArrays"); truncated && truncated->isArray() && !truncated->members.empty()) {
            std::vector<std::string> names;
            for (const auto& [index, value] : truncated->members) names.push_back(value.string("field"));
            parts.push_back("truncated " + MongoText::join(names, ", "));
        }
    } else if (auto full = change.get("fullDocument"); full && full->isDocument()) {
        std::vector<std::string> names;
        for (const auto& [name, value] : full->members) if (name != "_id") names.push_back(name);
        parts.push_back(MongoText::join(names, ", "));
    }
    event.changed = MongoText::join(parts, "; ");
    return event;
}

// Adds events that arrived (oldest first) to the list kept newest first, keeping the newest `kept`.
inline void keep(std::vector<Event>& events, const std::vector<Event>& arrived) {
    for (const auto& event : arrived) events.insert(events.begin(), event);
    if (events.size() > kept) events.resize(kept);
}

inline std::string role(const std::string& operation) {
    return operation == "insert" ? "teal" : operation == "update" || operation == "replace" ? "accent" : operation == "delete" ? "warn" : "muted";
}

inline InsightReport report(const std::string& collection, const std::vector<Event>& events, const std::string& status,
                            std::optional<int64_t> since, const std::string& note) {
    std::map<std::string, int> tally;
    for (const auto& event : events) ++tally[event.operation];
    std::vector<std::pair<std::string, int>> counts(tally.begin(), tally.end());
    std::ranges::stable_sort(counts, [](const auto& a, const auto& b) { return a.second > b.second; });
    std::vector<std::string> byOperation;
    for (const auto& [operation, count] : counts) byOperation.push_back(operation + " " + MongoText::count(count));
    InsightReport report;
    report.facts = ServerFacts::kept({
        {"Collection", collection},
        {"Status", status},
        {"Events shown", !note.empty() ? "" : events.empty() ? "None yet" : MongoText::count(static_cast<long long>(events.size())) + (events.size() >= kept ? " (the newest 200)" : "")},
        {"By operation", MongoText::join(byOperation, " · ")},
        {"Watching since", since ? MongoText::time(*since) : ""}});
    if (!counts.empty()) {
        std::vector<Figures::BarRow> rows;
        const double most = counts.front().second;
        for (const auto& [operation, count] : counts) {
            const auto tip = operation + ": " + MongoText::count(count) + " events";
            rows.push_back({operation, {{count / most, role(operation), tip}}, MongoText::count(count), "", tip});
        }
        report.figure = Figures::bars(rows, 860, 120, 80);
    }
    auto table = Figures::table({"Time", "Operation", "Document key", "Changed fields"});
    for (const auto& event : events) Figures::addRow(table, {event.time ? MongoText::time(*event.time) : "", event.operation, event.key, event.changed});
    report.caption = !note.empty() ? note
        : "Newest first. DB Cowboy keeps the last 200 events and only reads the change stream; updates list the fields they set, not whole documents.";
    report.sections.push_back({"Events", !note.empty() ? note : events.empty() ? "Nothing has changed since watching started." : "", std::move(table)});
    return report;
}

// Empty when the server can open a change stream (a replica set member or mongos); otherwise why not.
inline std::string note(const MongoWorkspace& workspace) {
    auto [hello, code] = workspace.adminCommand(R"({"hello": 1})");
    if (!hello) throw std::runtime_error("MongoDB did not answer. Check the endpoint, TLS, and credentials.");
    (void)code;
    return !MongoWorkspace::field(hello.get(), {"setName"}).empty() || MongoWorkspace::field(hello.get(), {"msg"}) == "isdbgrid" ? "" : needsReplicaSet;
}

// An open change stream on one collection, from now on, with its own client. next waits up to a second for events.
// Used from one thread at a time.
class Stream {
    std::unique_ptr<MongoWorkspace> workspace;
    MongoText::Collection handle{nullptr, mongoc_collection_destroy};
    std::unique_ptr<mongoc_change_stream_t, decltype(&mongoc_change_stream_destroy)> stream{nullptr, mongoc_change_stream_destroy};

    void check() {
        bson_error_t error{};
        const bson_t* reply = nullptr;
        if (!mongoc_change_stream_error_document(stream.get(), &error, &reply)) return;
        if (standalone(error.code, error.message)) throw std::invalid_argument(needsReplicaSet);
        throw std::runtime_error(std::string("The change stream stopped: ") + error.message);
    }

public:
    Stream(const std::string& address, const std::string& database, const std::string& name, GCancellable* cancel = nullptr)
        : workspace(std::make_unique<MongoWorkspace>(address, database)) {
        MongoText::requireCollection(*workspace, name, "Select a collection to watch.", cancel);
        handle = MongoText::collection(*workspace, name);
        bson_t pipeline = BSON_INITIALIZER, options = BSON_INITIALIZER;
        BSON_APPEND_INT64(&options, "maxAwaitTimeMS", 1000);
        BSON_APPEND_INT32(&options, "batchSize", 100);
        stream.reset(mongoc_collection_watch(handle.get(), &pipeline, &options));
        bson_destroy(&pipeline);
        bson_destroy(&options);
        check();
    }

    std::vector<Event> next(GCancellable* cancel = nullptr) {
        std::vector<Event> arrived;
        const bson_t* change = nullptr;
        while (arrived.size() < 100) {
            MongoText::stopIfCancelled(cancel);
            if (!mongoc_change_stream_next(stream.get(), &change)) break;
            arrived.push_back(read(MongoValue::document(change)));
        }
        check();
        return arrived;
    }
};
}  // namespace MongoChanges

// Time series collections (README, MongoDB time series): their settings from listCollections, and the newest
// measurements drawn as a line chart over the time field, one line per metaField value.
namespace MongoTimeSeries {
constexpr size_t pointLimit = 1000, maxSeries = 8;

struct Settings {
    std::string name, timeField, metaField, granularity;
    std::optional<long long> bucketMaxSpanSeconds, bucketRoundingSeconds, expireAfterSeconds;
};
struct Point {
    int64_t time = 0;
    std::string series;
    std::vector<std::pair<std::string, double>> values;
    std::optional<double> value(const std::string& name) const {
        for (const auto& [key, number] : values) if (key == name) return number;
        return std::nullopt;
    }
};
struct Reading {
    std::string collection;
    std::optional<Settings> current;
    std::vector<Settings> all;
    std::vector<Point> points;
    std::vector<std::string> measures;
    std::string measure;
};

// A time series collection's settings from its listCollections entry, or nothing when it isn't one.
inline std::optional<Settings> read(const MongoValue& entry) {
    if (entry.string("type") != "timeseries") return std::nullopt;
    static const MongoValue none{MongoValue::Kind::document};
    const auto options = entry.get("options") && entry.get("options")->isDocument() ? entry.get("options") : &none;
    const auto series = options->get("timeseries") && options->get("timeseries")->isDocument() ? options->get("timeseries") : &none;
    return Settings{entry.string("name"), series->string("timeField"), series->string("metaField"), series->string("granularity"),
                    series->whole("bucketMaxSpanSeconds"), series->whole("bucketRoundingSeconds"), options->whole("expireAfterSeconds")};
}

// A series name for a metaField value: a string as it is, a document's single value, else relaxed JSON.
inline std::string seriesName(const MongoValue* meta) {
    if (!meta) return "All measurements";
    if (meta->isDocument() && meta->members.size() == 1 && !meta->members[0].second.isDocument() && !meta->members[0].second.isArray())
        return MongoText::show(meta->members[0].second);
    return MongoText::show(*meta);
}

inline std::optional<Point> readPoint(const MongoValue& document, const Settings& settings) {
    const auto time = document.get(settings.timeField);
    if (!time || time->kind != MongoValue::Kind::date) return std::nullopt;
    Point point{time->integer, seriesName(settings.metaField.empty() ? nullptr : document.get(settings.metaField)), {}};
    for (const auto& [name, value] : document.members)
        if (name != "_id" && name != settings.timeField && name != settings.metaField && value.isNumber()) point.values.emplace_back(name, value.toDouble());
    return point;
}

inline std::vector<std::string> measuresOf(const std::vector<Point>& points) {
    std::vector<std::string> seen;
    for (const auto& point : points)
        for (const auto& [name, value] : point.values)
            if (std::ranges::find(seen, name) == seen.end()) seen.push_back(name);
    return seen;
}

inline std::string tickTime(int64_t milliseconds, int64_t span) {
    return MongoText::formatTime(milliseconds, span < 86400000LL ? "%H:%M" : span < 60 * 86400000LL ? "%m-%d %H:%M" : "%Y-%m-%d");
}

// A line chart: value against time, one coloured line per series (the first eight by name), dots with tooltips when
// there are few enough points, gridlines with value labels at the left and times underneath.
inline Figure chart(const std::vector<Point>& points, const std::string& measure, double width = 860, double height = 260) {
    Figure figure{width, height, {}};
    std::vector<const Point*> drawn;
    for (const auto& point : points) if (point.value(measure)) drawn.push_back(&point);
    if (drawn.empty()) {
        figure.height = 40;
        figure.marks.push_back({"Text", 0, 8, 0, 0, "muted", measure.empty() ? "No numeric fields to draw." : "No values for " + measure + "."});
        return figure;
    }
    std::set<std::string> distinct;
    for (auto point : drawn) distinct.insert(point->series);
    std::vector<std::string> names(distinct.begin(), distinct.end());
    if (names.size() > maxSeries) names.resize(maxSeries);
    std::erase_if(drawn, [&](const Point* point) { return std::ranges::find(names, point->series) == names.end(); });
    const double left = 64, right = width - 16, top = 30, bottom = height - 24;
    int64_t first = drawn.front()->time, last = first;
    double low = *drawn.front()->value(measure), high = low;
    for (auto point : drawn) {
        first = std::min(first, point->time); last = std::max(last, point->time);
        low = std::min(low, *point->value(measure)); high = std::max(high, *point->value(measure));
    }
    if (last == first) { first -= 60000; last += 60000; }
    if (high == low) { low -= 1; high += 1; }
    auto X = [&](int64_t t) { return left + static_cast<double>(t - first) / static_cast<double>(last - first) * (right - left); };
    auto Y = [&](double v) { return bottom - (v - low) / (high - low) * (bottom - top); };
    for (int i = 0; i <= 4; ++i) {
        const double value = low + (high - low) * i / 4, y = Y(value);
        figure.marks.push_back({"Line", left, y, right - left, 0, "line"});
        figure.marks.push_back({"Text", 0, y - 8, left - 8, 0, "muted", MongoText::number(value), "", "", 11});
        const int64_t tick = first + (last - first) * i / 4;
        figure.marks.push_back({"Label", std::clamp(X(tick) - 50, 0.0, width - 100), bottom + 6, 100, 0, "muted", tickTime(tick, last - first), "", "", 11});
    }
    const bool dots = drawn.size() <= 400;
    double legend = left;
    for (size_t s = 0; s < names.size(); ++s) {
        const auto role = Figures::series(static_cast<int>(s));
        std::vector<const Point*> line;
        for (auto point : drawn) if (point->series == names[s]) line.push_back(point);
        std::ranges::stable_sort(line, {}, &Point::time);
        for (size_t i = 1; i < line.size(); ++i) {
            const double x1 = X(line[i - 1]->time), y1 = Y(*line[i - 1]->value(measure));
            figure.marks.push_back({"Line", x1, y1, X(line[i]->time) - x1, Y(*line[i]->value(measure)) - y1, role});
        }
        if (dots)
            for (auto point : line)
                figure.marks.push_back({"Dot", X(point->time) - 3, Y(*point->value(measure)) - 3, 6, 6, role, "", "",
                    point->series + " · " + MongoText::time(point->time) + " · " + measure + " " + MongoText::number(*point->value(measure))});
        figure.marks.push_back({"Rect", legend, 5, 10, 10, role, "", "", names[s]});
        figure.marks.push_back({"Text", legend + 14, 2, 0, 0, "muted", names[s], "", "", 11});
        legend += 14 + std::min<double>(static_cast<double>(g_utf8_strlen(names[s].c_str(), -1)), 24) * 6.5 + 16;
    }
    return figure;
}

inline InsightReport report(const Reading& reading) {
    auto all = Figures::table({"Collection", "Time field", "Meta field", "Granularity", "Bucket span"});
    for (const auto& s : reading.all)
        Figures::addRow(all, {s.name, s.timeField, s.metaField, s.granularity, s.bucketMaxSpanSeconds ? MongoText::duration(*s.bucketMaxSpanSeconds) : ""});
    InsightSection listed{"Time series collections", reading.all.empty() ? "This database has no time series collections. They need MongoDB 5.0 or later." : "", std::move(all)};
    InsightReport report;
    if (!reading.current) {
        report.facts = ServerFacts::kept({{"Collection", reading.collection}, {"Type", "Not a time series collection"}});
        report.caption = reading.collection + " is not a time series collection." + (reading.all.empty()
            ? " This database has none; time series collections need MongoDB 5.0 or later."
            : " The time series collections in this database are listed below.");
        report.sections.push_back(std::move(listed));
        return report;
    }
    const auto& settings = *reading.current;
    std::set<std::string> series;
    int64_t from = 0, to = 0;
    for (size_t i = 0; i < reading.points.size(); ++i) {
        series.insert(reading.points[i].series);
        from = i ? std::min(from, reading.points[i].time) : reading.points[i].time;
        to = i ? std::max(to, reading.points[i].time) : reading.points[i].time;
    }
    report.facts = ServerFacts::kept({
        {"Collection", settings.name},
        {"Time field", settings.timeField},
        {"Meta field", MongoText::orIfEmpty(settings.metaField, "None")},
        {"Granularity", MongoText::orIfEmpty(settings.granularity, "Custom buckets")},
        {"Bucket span", settings.bucketMaxSpanSeconds ? MongoText::duration(*settings.bucketMaxSpanSeconds) : ""},
        {"Bucket rounding", settings.bucketRoundingSeconds ? MongoText::duration(*settings.bucketRoundingSeconds) : ""},
        {"Expire after", settings.expireAfterSeconds ? MongoText::duration(*settings.expireAfterSeconds) : ""},
        {"Measures", MongoText::orIfEmpty(MongoText::join(reading.measures, ", "), "None")},
        {"Points read", MongoText::count(static_cast<long long>(reading.points.size())) + (reading.points.size() >= pointLimit ? " (the newest 1,000)" : "")},
        {"Series", MongoText::count(static_cast<long long>(series.size()))},
        {"Range", reading.points.empty() ? "" : MongoText::time(from) + " to " + MongoText::time(to)}});
    auto table = Figures::table({"Time", "Series", MongoText::orIfEmpty(reading.measure, "Value")});
    std::vector<const Point*> shown;
    for (const auto& point : reading.points) if (point.value(reading.measure)) shown.push_back(&point);
    std::ranges::stable_sort(shown, std::greater{}, &Point::time);
    for (auto point : shown) Figures::addRow(table, {MongoText::time(point->time), point->series, MongoText::number(*point->value(reading.measure))});
    if (reading.points.empty()) report.caption = settings.name + " has no measurements yet.";
    else {
        report.caption = reading.measure + " over " + settings.timeField + ", " +
            (settings.metaField.empty() ? "one line" : "one line per " + settings.metaField + " value") + "; the newest 1,000 measurements at most." +
            (series.size() > maxSeries ? " The first 8 series by name are drawn." : "");
        report.figure = chart(reading.points, reading.measure);
    }
    report.sections.push_back({"Points", "Newest first.", std::move(table)});
    report.sections.push_back(std::move(listed));
    return report;
}

// A collection's time series settings and its newest measurements, with every time series collection here.
inline Reading load(const MongoWorkspace& workspace, const std::string& name, const std::string& measure, GCancellable* cancel = nullptr) {
    if (name.empty() || name.find('\0') != std::string::npos) throw std::invalid_argument("Select an available collection.");
    Reading reading;
    reading.collection = name;
    for (const auto& entry : MongoText::catalog(workspace, R"({"type": "timeseries"})", cancel))
        if (auto settings = read(entry)) reading.all.push_back(*settings);
    std::ranges::sort(reading.all, {}, &Settings::name);
    const auto current = std::ranges::find(reading.all, name, &Settings::name);
    if (current == reading.all.end()) return reading;
    reading.current = *current;
    const auto pipeline = "{\"pipeline\": [{\"$sort\": {" + MongoText::quoted(current->timeField) + ": -1}}, {\"$limit\": " + std::to_string(pointLimit) + "}]}";
    const auto found = MongoText::aggregateJson(workspace, name, pipeline, pointLimit, cancel);
    if (found.code) throw std::runtime_error("MongoDB declined the measurements (code " + std::to_string(found.code) + ").");
    for (const auto& document : found.documents)
        if (auto point = readPoint(document, *current)) reading.points.push_back(std::move(*point));
    std::ranges::reverse(reading.points);
    reading.measures = measuresOf(reading.points);
    reading.measure = std::ranges::find(reading.measures, measure) != reading.measures.end() ? measure : reading.measures.empty() ? "" : reading.measures.front();
    return reading;
}
}  // namespace MongoTimeSeries

// A collection's validator as a readable form (README, MongoDB validation): each field its $jsonSchema describes, with
// whether it's required, its type, and its rules; the validation level and action; and the raw validator.
namespace MongoValidation {
struct Rule { std::string field; bool required = false; std::string type, rules, description; };
struct Reading { std::string collection; std::optional<MongoValue> validator; std::string level, action; };

inline std::string names(const MongoValue& value) {
    if (!value.isArray()) return MongoText::show(value);
    std::vector<std::string> parts;
    for (const auto& [index, item] : value.members) parts.push_back(MongoText::show(item));
    return MongoText::join(parts, ", ");
}

inline std::string types(const MongoValue& schema) {
    if (auto bson = schema.get("bsonType")) return names(*bson);
    if (auto type = schema.get("type")) return names(*type);
    return schema.get("enum") ? "enum" : "any";
}

// The rules of one field's schema, in a fixed order, as "minimum 0 · maximum 500".
inline std::string rules(const MongoValue& schema) {
    std::vector<std::string> parts;
    if (auto choices = schema.get("enum"); choices && choices->isArray()) parts.push_back("one of " + names(*choices));
    for (const char* key : {"minimum", "exclusiveMinimum", "maximum", "exclusiveMaximum", "minLength", "maxLength", "pattern",
                            "minItems", "maxItems", "uniqueItems", "minProperties", "maxProperties"})
        if (auto value = schema.get(key)) parts.push_back(std::string(key) + " " + MongoText::show(*value));
    if (auto more = schema.get("additionalProperties"))
        parts.push_back(more->kind == MongoValue::Kind::boolean && !more->flag ? "no other fields" : more->isDocument() ? "other fields must match a schema" : "other fields allowed");
    for (const char* key : {"anyOf", "oneOf", "allOf"})
        if (auto options = schema.get(key); options && options->isArray()) parts.push_back(std::string(key) + " " + std::to_string(options->members.size()) + " schemas");
    if (schema.get("not")) parts.push_back("must not match a schema");
    if (auto patterns = schema.get("patternProperties"); patterns && patterns->isDocument()) {
        std::vector<std::string> keys;
        for (const auto& [key, value] : patterns->members) keys.push_back(key);
        parts.push_back("fields matching " + MongoText::join(keys, ", "));
    }
    return MongoText::join(parts, " · ");
}

inline Rule row(const std::string& path, bool required, const MongoValue& schema) {
    auto description = schema.string("description");
    if (description.empty()) description = schema.string("title");
    return {path, required, types(schema), rules(schema), description};
}

inline std::vector<Rule> fields(const MongoValue& schema, const std::string& prefix = "");

inline std::vector<Rule> children(const MongoValue& schema, const std::string& path) {
    auto rows = fields(schema, path);
    if (auto items = schema.get("items")) {
        if (items->isDocument()) {
            rows.push_back(row(path + "[]", false, *items));
            for (auto& child : children(*items, path + "[]")) rows.push_back(std::move(child));
        } else if (items->isArray()) {
            for (size_t i = 0; i < items->members.size(); ++i) {
                const auto& position = items->members[i].second;
                if (!position.isDocument()) continue;
                const auto at = path + "[" + std::to_string(i) + "]";
                rows.push_back(row(at, false, position));
                for (auto& child : children(position, at)) rows.push_back(std::move(child));
            }
        }
    }
    return rows;
}

// Every field a $jsonSchema describes, depth first: properties, then array items as name[].
inline std::vector<Rule> fields(const MongoValue& schema, const std::string& prefix) {
    std::vector<Rule> rows;
    std::set<std::string> required;
    if (auto names = schema.get("required"); names && names->isArray())
        for (const auto& [index, name] : names->members) if (name.isString()) required.insert(name.text);
    if (auto properties = schema.get("properties"); properties && properties->isDocument())
        for (const auto& [name, sub] : properties->members) {
            const auto path = prefix.empty() ? name : prefix + "." + name;
            static const MongoValue none{MongoValue::Kind::document};
            const auto& schemaOf = sub.isDocument() ? sub : none;
            rows.push_back(row(path, required.contains(name), schemaOf));
            for (auto& child : children(schemaOf, path)) rows.push_back(std::move(child));
        }
    return rows;
}

inline std::string levelMeaning(const std::string& level) {
    if (level == "off") return "Validation is off, so nothing is checked.";
    if (level == "moderate") return "Inserts, and updates to documents that already pass, are checked; documents that already fail can still be updated.";
    return "Every insert and update is checked.";
}

inline std::string actionMeaning(const std::string& action) {
    if (action == "warn") return "A document that fails is still written, and the server logs a warning.";
    if (action == "errorAndLog") return "A document that fails is rejected, and the server logs it.";
    return "A document that fails is rejected.";
}

inline InsightReport report(const Reading& reading) {
    InsightReport report;
    auto table = Figures::table({"Field", "Required", "Type", "Rules", "Description"});
    if (!reading.validator || reading.validator->members.empty()) {
        report.facts = ServerFacts::kept({{"Collection", reading.collection}, {"Validator", "None"}});
        report.caption = reading.collection + " has no validator, so MongoDB accepts any document here.";
        report.sections.push_back({"Fields", "No validator is configured.", std::move(table)});
        return report;
    }
    const auto& validator = *reading.validator;
    const auto schema = validator.get("$jsonSchema") && validator.get("$jsonSchema")->isDocument() ? validator.get("$jsonSchema") : nullptr;
    std::vector<std::pair<std::string, const MongoValue*>> operators;
    for (const auto& [name, value] : validator.members) if (name != "$jsonSchema") operators.emplace_back(name, &value);
    const auto rows = schema ? fields(*schema) : std::vector<Rule>{};
    for (const auto& rule : rows) Figures::addRow(table, {rule.field, rule.required ? "Yes" : "", rule.type, rule.rules, rule.description});
    const auto level = MongoText::orIfEmpty(reading.level, "strict"), action = MongoText::orIfEmpty(reading.action, "error");
    std::string top;
    if (schema) if (auto required = schema->get("required"); required && required->isArray()) top = names(*required);
    const auto more = schema ? schema->get("additionalProperties") : nullptr;
    const auto documentType = schema ? types(*schema) : "";
    report.facts = ServerFacts::kept({
        {"Collection", reading.collection},
        {"Validation level", reading.level.empty() ? "strict (the default)" : level},
        {"Validation action", reading.action.empty() ? "error (the default)" : action},
        {"Rules from", schema && !operators.empty() ? "$jsonSchema and query operators" : schema ? "$jsonSchema" : "Query operators"},
        {"Required fields", schema ? MongoText::orIfEmpty(top, "None") : ""},
        {"Fields described", schema ? MongoText::count(static_cast<long long>(rows.size())) : ""},
        {"Other fields", !schema ? "" : more && more->kind == MongoValue::Kind::boolean && !more->flag ? "Not allowed" : "Allowed"},
        {"Document type", documentType == "any" ? "" : documentType}});
    report.caption = levelMeaning(level) + " " + actionMeaning(action);
    report.sections.push_back({"Fields", schema ? "" : "This validator uses query operators only; they are listed under Query operators.", std::move(table)});
    if (!operators.empty()) {
        auto query = Figures::table({"Operator", "Extended JSON"});
        for (const auto& [name, value] : operators) Figures::addRow(query, {name, MongoText::json(*value)});
        report.sections.push_back({"Query operators", "Conditions outside $jsonSchema; a document must match them too.", std::move(query)});
    }
    MongoValue full{MongoValue::Kind::document};
    full.members.emplace_back("validator", validator);
    if (!reading.level.empty()) { MongoValue text{MongoValue::Kind::string}; text.text = reading.level; full.members.emplace_back("validationLevel", text); }
    if (!reading.action.empty()) { MongoValue text{MongoValue::Kind::string}; text.text = reading.action; full.members.emplace_back("validationAction", text); }
    std::vector<std::string> lines;
    MongoText::pretty(full, 0, lines, "");
    auto raw = Figures::table({"Extended JSON"});
    for (const auto& line : lines) Figures::addRow(raw, {line});
    report.sections.push_back({"Raw", "The validator and settings as stored, in relaxed Extended JSON.", std::move(raw)});
    return report;
}

inline Reading load(const MongoWorkspace& workspace, const std::string& name, GCancellable* cancel = nullptr) {
    MongoText::requireCollection(workspace, name, "Select a collection to see its validation rules.", cancel);
    const auto entries = MongoText::catalog(workspace, "{\"name\": " + MongoText::quoted(name) + "}", cancel);
    if (entries.empty()) throw std::runtime_error("The collection is no longer available. Refresh the collection list.");
    static const MongoValue none{MongoValue::Kind::document};
    const auto options = entries.front().get("options") && entries.front().get("options")->isDocument() ? entries.front().get("options") : &none;
    Reading reading{name, std::nullopt, options->string("validationLevel"), options->string("validationAction")};
    if (auto validator = options->get("validator"); validator && validator->isDocument()) reading.validator = *validator;
    return reading;
}
}  // namespace MongoValidation

// GridFS (README, MongoDB GridFS): buckets (name.files beside name.chunks), their files, and a preview read from the
// chunks: the first 64 KB of text, or a PNG, JPEG, GIF or WebP image up to 16 MB. Everything here only reads.
namespace MongoGridFs {
constexpr size_t textBytes = 64 * 1024, imageBytes = 16 * 1024 * 1024, fileLimit = 200;

struct FileEntry {
    std::string filter;  // {"files_id": <the file's _id>} as canonical Extended JSON, to read its chunks
    std::string id, name;
    long long length = 0;
    int chunkSize = 0;
    std::optional<int64_t> uploaded;
    std::string contentType;
    long long chunks() const { return chunkSize > 0 ? (length + chunkSize - 1) / chunkSize : 0; }
};

// A preview: its kind (text, png, jpeg, gif, webp or binary), the bytes read, whether it stops short, and a note.
struct Preview { std::string kind; std::string bytes; bool truncated = false; std::string note; };

inline std::vector<std::string> buckets(const std::vector<std::string>& collections) {
    const std::set<std::string> names(collections.begin(), collections.end());
    std::vector<std::string> found;
    for (const auto& name : names)
        if (name.size() > 6 && name.ends_with(".files") && names.contains(name.substr(0, name.size() - 6) + ".chunks"))
            found.push_back(name.substr(0, name.size() - 6));
    return found;
}

// The bytes as UTF-8 text, dropping a character cut at the end when the read stopped short.
inline std::optional<std::string> utf8(std::string_view bytes, bool truncated) {
    for (size_t cut = 0; cut <= (truncated ? std::min<size_t>(3, bytes.size()) : 0); ++cut)
        if (g_utf8_validate_len(bytes.data(), bytes.size() - cut, nullptr)) return std::string(bytes.substr(0, bytes.size() - cut));
    return std::nullopt;
}

// What the first bytes are: png, jpeg, gif, webp, text (UTF-8 without NUL) or binary.
inline std::string kind(std::string_view head, bool truncated) {
    if (head.starts_with(std::string_view("\x89PNG\r\n\x1a\n", 8))) return "png";
    if (head.starts_with("\xFF\xD8\xFF")) return "jpeg";
    if (head.starts_with("GIF87a") || head.starts_with("GIF89a")) return "gif";
    if (head.size() >= 12 && head.starts_with("RIFF") && head.substr(8, 4) == "WEBP") return "webp";
    return !head.empty() && head.find('\0') == std::string_view::npos && utf8(head, truncated) ? "text" : "binary";
}

inline std::string kindName(const std::string& kind) {
    if (kind == "png") return "PNG image";
    if (kind == "jpeg") return "JPEG image";
    if (kind == "gif") return "GIF image";
    if (kind == "webp") return "WebP image";
    return kind == "text" ? "Text" : "Binary data";
}

inline InsightReport report(const std::string& bucket, const std::vector<std::string>& buckets, const std::vector<FileEntry>& files,
                            const FileEntry* chosen, const Preview* preview) {
    InsightReport report;
    if (buckets.empty()) {
        report.facts = ServerFacts::kept({{"Buckets", "None"}});
        report.caption = "This database has no GridFS buckets. A bucket is a pair of collections named name.files and name.chunks.";
        return report;
    }
    double total = 0, largest = 1;
    for (const auto& file : files) { total += static_cast<double>(file.length); largest = std::max(largest, static_cast<double>(file.length)); }
    std::string described;
    if (chosen && preview)
        described = !preview->note.empty() ? preview->note
            : preview->kind == "text" && preview->truncated ? "Text, the first " + Figures::bytes(static_cast<double>(preview->bytes.size())) + " of " + Figures::bytes(static_cast<double>(chosen->length))
            : kindName(preview->kind) + ", " + Figures::bytes(static_cast<double>(preview->bytes.size()));
    report.facts = ServerFacts::kept({
        {"Bucket", bucket},
        {"Files", MongoText::count(static_cast<long long>(files.size())) + (files.size() >= fileLimit ? " (the newest 200)" : "")},
        {"Total size", Figures::bytes(total)},
        {"Buckets here", MongoText::join(buckets, ", ")},
        {"Previewing", chosen ? chosen->name : ""},
        {"Preview", described}});
    auto table = Figures::table({"File", "Size", "Content type", "Uploaded", "Chunk size", "Chunks", "_id"});
    std::vector<Figures::BarRow> rows;
    for (size_t i = 0; i < files.size(); ++i) {
        const auto& f = files[i];
        Figures::addRow(table, {f.name, Figures::bytes(static_cast<double>(f.length)), f.contentType, f.uploaded ? MongoText::time(*f.uploaded) : "",
                                Figures::bytes(f.chunkSize), MongoText::count(f.chunks()), f.id});
        if (i < 40)
            rows.push_back({f.name, {{static_cast<double>(f.length) / largest, chosen && chosen->filter == f.filter ? "accent" : "teal", ""}},
                            Figures::bytes(static_cast<double>(f.length)), std::to_string(i),
                            f.name + " · " + Figures::bytes(static_cast<double>(f.length)) + (f.contentType.empty() ? "" : " · " + f.contentType)});
    }
    if (!files.empty()) {
        report.figure = Figures::bars(rows, 860, 220, 110);
        report.caption = "File sizes. Click a file to preview it: text shows its first 64 KB, and PNG, JPEG, GIF and WebP images show in full up to 16 MB. Previews read the chunks only.";
    }
    report.sections.push_back({"Files", files.empty() ? bucket + " has no files." : "Newest first, by upload date.", std::move(table)});
    if (chosen && preview && preview->kind == "text") {
        auto lines = Figures::table({"Line", "Text"});
        const auto text = utf8(preview->bytes, preview->truncated).value_or("");
        size_t start = 0, number = 0;
        while (number < 2000) {
            const auto end = text.find('\n', start);
            auto line = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            Figures::addRow(lines, {std::to_string(++number), line});
            if (end == std::string::npos) break;
            start = end + 1;
        }
        report.sections.insert(report.sections.begin(), InsightSection{"Preview", preview->truncated ? "The first " + Figures::bytes(static_cast<double>(preview->bytes.size())) + " of " + chosen->name + "." : chosen->name, std::move(lines)});
    } else if (chosen && preview && preview->kind == "binary") {
        auto dump = Figures::table({"Offset", "Hex", "Text"});
        for (size_t at = 0; at < std::min<size_t>(preview->bytes.size(), 512); at += 16) {
            std::string hex, text;
            for (size_t i = at; i < std::min(at + 16, preview->bytes.size()); ++i) {
                const auto byte = static_cast<unsigned char>(preview->bytes[i]);
                char pair[4];
                g_snprintf(pair, sizeof pair, "%02x", byte);
                hex += (i > at ? " " : "") + std::string(pair);
                text += byte >= 32 && byte < 127 ? static_cast<char>(byte) : '.';
            }
            char offset[8];
            g_snprintf(offset, sizeof offset, "%04zX", at);
            Figures::addRow(dump, {offset, hex, text});
        }
        report.sections.insert(report.sections.begin(), InsightSection{"Preview", chosen->name + " isn't text or an image DB Cowboy draws; its first bytes are shown.", std::move(dump)});
    }
    return report;
}

// The GridFS buckets among the collections this account can list.
inline std::vector<std::string> buckets(MongoWorkspace& workspace, GCancellable* cancel = nullptr) {
    std::vector<std::string> names;
    for (const auto& source : workspace.refreshCollections(cancel)) if (!source.view) names.push_back(source.name);
    return buckets(names);
}

// A bucket's files, newest first, at most fileLimit.
inline std::vector<FileEntry> files(MongoWorkspace& workspace, const std::string& bucket, GCancellable* cancel = nullptr) {
    const auto known = buckets(workspace, cancel);
    if (std::ranges::find(known, bucket) == known.end()) throw std::invalid_argument("Choose a GridFS bucket.");
    auto handle = MongoText::collection(workspace, bucket + ".files");
    std::unique_ptr<bson_t, decltype(&bson_destroy)> options(bson_new_from_json(reinterpret_cast<const uint8_t*>(
        R"({"sort": {"uploadDate": -1, "_id": -1}, "limit": 200, "maxTimeMS": 10000})"), -1, nullptr), bson_destroy);
    bson_t filter = BSON_INITIALIZER;
    MongoText::Cursor cursor(mongoc_collection_find_with_opts(handle.get(), &filter, options.get(), nullptr), mongoc_cursor_destroy);
    bson_destroy(&filter);
    std::vector<FileEntry> found;
    const bson_t* document = nullptr;
    while (found.size() < fileLimit) {
        MongoText::stopIfCancelled(cancel);
        if (!mongoc_cursor_next(cursor.get(), &document)) break;
        const auto file = MongoValue::document(document);
        FileEntry entry;
        bson_iter_t id;
        if (bson_iter_init_find(&id, document, "_id")) {
            bson_t key = BSON_INITIALIZER;
            bson_append_iter(&key, "files_id", -1, &id);
            std::unique_ptr<char, decltype(&bson_free)> json(bson_as_canonical_extended_json(&key, nullptr), bson_free);
            bson_destroy(&key);
            entry.filter = json ? json.get() : "";
            entry.id = MongoText::show(MongoValue::read(id));
        }
        entry.name = MongoText::orIfEmpty(file.string("filename"), "(no name)");
        entry.length = file.whole("length").value_or(0);
        entry.chunkSize = static_cast<int>(file.whole("chunkSize").value_or(0));
        if (auto date = file.get("uploadDate"); date && date->kind == MongoValue::Kind::date) entry.uploaded = date->integer;
        entry.contentType = file.string("contentType");
        if (entry.contentType.empty()) if (auto metadata = file.get("metadata"); metadata && metadata->isDocument()) entry.contentType = metadata->string("contentType");
        found.push_back(std::move(entry));
    }
    bson_error_t error{};
    if (mongoc_cursor_error(cursor.get(), &error)) throw std::runtime_error("MongoDB declined the GridFS file list (code " + std::to_string(error.code) + ").");
    return found;
}

// Reads a file's chunks in order: up to 64 KB for text, the whole file for an image up to 16 MB, 512 bytes of anything
// else. A missing chunk ends the preview with a note.
inline Preview preview(MongoWorkspace& workspace, const std::string& bucket, const FileEntry& file, GCancellable* cancel = nullptr) {
    const auto known = buckets(workspace, cancel);
    if (std::ranges::find(known, bucket) == known.end()) throw std::invalid_argument("Choose a GridFS bucket.");
    std::unique_ptr<bson_t, decltype(&bson_destroy)> filter(bson_new_from_json(reinterpret_cast<const uint8_t*>(file.filter.c_str()), -1, nullptr), bson_destroy);
    if (!filter) throw std::invalid_argument("Choose a GridFS file.");
    auto handle = MongoText::collection(workspace, bucket + ".chunks");
    std::unique_ptr<bson_t, decltype(&bson_destroy)> options(bson_new_from_json(reinterpret_cast<const uint8_t*>(
        R"({"sort": {"n": 1}, "maxTimeMS": 30000, "batchSize": 4})"), -1, nullptr), bson_destroy);
    MongoText::Cursor cursor(mongoc_collection_find_with_opts(handle.get(), filter.get(), options.get(), nullptr), mongoc_cursor_destroy);
    Preview result;
    size_t limit = textBytes;
    long long expected = 0;
    const bson_t* chunk = nullptr;
    while (result.bytes.size() < limit) {
        MongoText::stopIfCancelled(cancel);
        if (!mongoc_cursor_next(cursor.get(), &chunk)) break;
        const auto value = MongoValue::document(chunk);
        if (value.whole("n").value_or(-1) != expected) { result.note = "Chunk " + std::to_string(expected) + " is missing, so the preview stops there."; break; }
        ++expected;
        if (auto data = value.get("data"); data && data->kind == MongoValue::Kind::binary) result.bytes += data->text;
        if (result.kind.empty()) {
            result.kind = kind(result.bytes, static_cast<long long>(result.bytes.size()) < file.length);
            if (result.kind == "png" || result.kind == "jpeg" || result.kind == "gif" || result.kind == "webp") {
                if (file.length > static_cast<long long>(imageBytes))
                    return {result.kind, "", true, "This image is " + Figures::bytes(static_cast<double>(file.length)) + "; DB Cowboy previews images up to 16 MB."};
                limit = imageBytes;
            } else if (result.kind == "binary") limit = 512;
        }
    }
    bson_error_t error{};
    if (mongoc_cursor_error(cursor.get(), &error)) throw std::runtime_error("MongoDB declined the GridFS chunks (code " + std::to_string(error.code) + ").");
    if (result.kind.empty()) result.kind = "binary";
    result.truncated = static_cast<long long>(result.bytes.size()) < file.length;
    if (result.bytes.size() > limit) result.bytes.resize(limit);
    if (result.kind == "text" && result.truncated && !utf8(result.bytes, true)) result.kind = "binary";
    if (result.bytes.empty() && result.note.empty()) result.note = file.length == 0 ? "The file is empty." : "The file has no chunks.";
    return result;
}
}  // namespace MongoGridFs

// Index health (README, MongoDB index health): each index's size from $collStats and how often it has been used since
// the counters started from $indexStats, flagging indexes nothing has used.
namespace MongoIndexHealth {
inline const std::string usageNeedsPrivilege = "Index usage needs the indexStats privilege: the clusterMonitor role, or a role that grants indexStats on this database.";
inline const std::string sizeNeedsPrivilege = "Index sizes need the collStats privilege, which the read role includes.";

struct Index { std::string name, keys; std::optional<long long> size, uses; std::optional<int64_t> since; };
struct Reading { std::string collection; std::vector<Index> indexes; std::optional<long long> totalSize; std::string sizeNote, usageNote; };

// Unused: no recorded use, apart from the _id index, which MongoDB always keeps.
inline bool unused(const Index& index) { return index.uses && *index.uses == 0 && index.name != "_id_"; }

inline InsightReport report(const Reading& reading) {
    InsightReport report;
    std::vector<std::string> idle;
    std::optional<int64_t> since;
    double largest = 1;
    for (const auto& index : reading.indexes) {
        if (unused(index)) idle.push_back(index.name);
        if (index.since && (!since || *index.since < *since)) since = index.since;
        if (index.size) largest = std::max(largest, static_cast<double>(*index.size));
    }
    const bool usage = reading.usageNote.empty();
    report.facts = ServerFacts::kept({
        {"Collection", reading.collection},
        {"Indexes", MongoText::count(static_cast<long long>(reading.indexes.size()))},
        {"Total index size", reading.totalSize ? Figures::bytes(static_cast<double>(*reading.totalSize)) : ""},
        {"Unused", usage ? (idle.empty() ? "None" : MongoText::join(idle, ", ")) : ""},
        {"Counting since", usage && since ? MongoText::time(*since) : ""},
        {"Index usage", reading.usageNote},
        {"Index sizes", reading.sizeNote}});
    std::vector<Figures::BarRow> rows;
    auto table = Figures::table({"Index", "Keys", "Size", "Uses", "Counting since", "Note"});
    for (const auto& i : reading.indexes) {
        std::vector<Figures::Segment> segments;
        if (i.size) segments.push_back({static_cast<double>(*i.size) / largest, unused(i) ? "warn" : "teal", ""});
        rows.push_back({i.name, segments,
                        (i.size ? Figures::bytes(static_cast<double>(*i.size)) : "size unknown") + " · " + (i.uses ? MongoText::count(*i.uses) + " uses" : "uses unknown"),
                        i.name, i.name + " · " + i.keys + (unused(i) ? " · not used since " + MongoText::time(i.since.value_or(0)) : "")});
        Figures::addRow(table, {i.name, i.keys, i.size ? Figures::bytes(static_cast<double>(*i.size)) : "", i.uses ? MongoText::count(*i.uses) : "",
                                i.since ? MongoText::time(*i.since) : "",
                                unused(i) ? "Not used since " + (i.since ? MongoText::time(*i.since) : std::string("the counters started"))
                                : i.name == "_id_" && i.uses && *i.uses == 0 ? "Required; MongoDB keeps it" : ""});
    }
    if (!rows.empty()) report.figure = Figures::bars(rows, 860, 220, 170);
    report.caption = "Bar length is each index's size on disk; amber marks an index with no recorded use. Usage counts start when the server starts or the index is built, so after a restart every index looks unused for a while.";
    report.sections.push_back({"Indexes", usage ? "" : reading.usageNote, std::move(table)});
    return report;
}

// Each index's size ($collStats storageStats) and use since the counters started ($indexStats). Each half the account
// may not read becomes a note saying which privilege it needs.
inline Reading load(const MongoWorkspace& workspace, const std::string& name, GCancellable* cancel = nullptr) {
    MongoText::requireCollection(workspace, name, "Select a collection to see its index health.", cancel);
    Reading reading;
    reading.collection = name;
    auto handle = MongoText::collection(workspace, name);
    bson_t options = BSON_INITIALIZER;
    BSON_APPEND_INT32(&options, "maxTimeMS", 10000);
    MongoText::Cursor listed(mongoc_collection_find_indexes_with_opts(handle.get(), &options), mongoc_cursor_destroy);
    bson_destroy(&options);
    const auto indexes = MongoText::drain(listed.get(), 1000, cancel);
    if (indexes.code) throw std::runtime_error("MongoDB declined the index list (code " + std::to_string(indexes.code) + ").");
    for (const auto& index : indexes.documents)
        reading.indexes.push_back({index.string("name"), index.get("key") ? MongoText::json(*index.get("key")) : "", std::nullopt, std::nullopt, std::nullopt});
    const auto stats = MongoText::aggregateJson(workspace, name, R"({"pipeline": [{"$collStats": {"storageStats": {}}}]})", 100, cancel);
    if (stats.code == 13) reading.sizeNote = sizeNeedsPrivilege;
    else if (stats.code) throw std::runtime_error("MongoDB declined $collStats (code " + std::to_string(stats.code) + ").");
    else {
        long long total = 0;
        std::map<std::string, long long> sizes;
        for (const auto& document : stats.documents)
            if (auto storage = document.get("storageStats"); storage && storage->isDocument()) {
                total += storage->whole("totalIndexSize").value_or(0);
                if (auto each = storage->get("indexSizes"); each && each->isDocument())
                    for (const auto& [index, size] : each->members) if (size.isNumber()) sizes[index] += std::llround(size.toDouble());
            }
        reading.totalSize = total;
        for (auto& index : reading.indexes) if (sizes.contains(index.name)) index.size = sizes[index.name];
    }
    const auto usage = MongoText::aggregateJson(workspace, name, R"({"pipeline": [{"$indexStats": {}}]})", 1000, cancel);
    if (usage.code == 13) reading.usageNote = usageNeedsPrivilege;
    else if (usage.code) throw std::runtime_error("MongoDB declined $indexStats (code " + std::to_string(usage.code) + ").");
    else {
        // A sharded collection reports each shard; add the uses and keep the earliest start.
        std::map<std::string, std::pair<long long, std::optional<int64_t>>> uses;
        for (const auto& document : usage.documents) {
            static const MongoValue none{MongoValue::Kind::document};
            const auto accesses = document.get("accesses") && document.get("accesses")->isDocument() ? document.get("accesses") : &none;
            const auto ops = accesses->whole("ops").value_or(0);
            std::optional<int64_t> started;
            if (auto at = accesses->get("since"); at && at->kind == MongoValue::Kind::date) started = at->integer;
            auto& entry = uses[document.string("name")];
            entry.first += ops;
            if (started && (!entry.second || *started < *entry.second)) entry.second = started;
        }
        for (auto& index : reading.indexes) {
            const auto found = uses.find(index.name);
            index.uses = found == uses.end() ? 0 : found->second.first;
            if (found != uses.end()) index.since = found->second.second;
        }
    }
    return reading;
}
}  // namespace MongoIndexHealth
