#pragma once

#include "cql_model.hpp"
#include "cql_cluster.hpp"

#include <functional>
#include <regex>

// Write time and TTL for the cells of one row (README, Cassandra cells): the row is read again by its primary key with
// SELECT WRITETIME(c), TTL(c) for each regular and static column. Key columns, counters and non-frozen collections or
// user-defined types have no single write time, so they are listed with the reason. Also the read consistency levels
// the workspace offers, with what each one means.
namespace CqlCells {
struct Cell {
    std::string column, kind, type, value;
    std::optional<long long> writeTime;
    std::optional<int> ttl;
    std::string note;
};
struct Plan { std::string statement; std::vector<CqlModel::Column> read; std::vector<Cell> others; std::string key, problem; };

inline std::string lower(std::string text) {
    for (auto& c : text) c = static_cast<char>(g_ascii_tolower(c));
    return text;
}

// Why a column has no single write time, or empty when WRITETIME and TTL can read it.
inline std::string unreadable(const std::string& type) {
    static const std::set<std::string> native{"ascii", "bigint", "blob", "boolean", "counter", "date", "decimal", "double", "duration", "float", "inet", "int",
        "smallint", "text", "time", "timestamp", "timeuuid", "tinyint", "uuid", "varchar", "varint"};
    const auto t = lower(type);
    if (t == "counter") return "Counters have no write time or TTL.";
    if (t.starts_with("list<") || t.starts_with("set<") || t.starts_with("map<"))
        return "A non-frozen collection keeps each element as its own cell, so it has no single write time or TTL.";
    if (!native.contains(t) && !t.starts_with("frozen<") && !t.starts_with("tuple<") && !t.starts_with("vector<") && !t.starts_with("'"))
        return "A non-frozen user-defined type keeps each field as its own cell, so it has no single write time or TTL.";
    return "";
}

inline std::string quote(const std::string& name) {
    std::string quoted = "\"";
    for (char c : name) { quoted += c; if (c == '"') quoted += c; }
    return quoted + '"';
}

inline bool matches(const std::string& text, const char* pattern) { return std::regex_match(text, std::regex(pattern)); }

// A key value as a CQL literal, from the text the workspace shows for it, or nullopt when that text can't stand for the
// value exactly (a shortened blob, a duration, a collection).
inline std::optional<std::string> literal(const std::string& type, const std::string& text) {
    const auto t = lower(type);
    const char* integer = R"(-?\d+)";
    if (t == "text" || t == "varchar" || t == "ascii") {
        std::string quoted = "'";
        for (char c : text) { quoted += c; if (c == '\'') quoted += c; }
        return quoted + "'";
    }
    if (t == "int" || t == "bigint" || t == "smallint" || t == "tinyint" || t == "varint") return matches(text, integer) ? std::optional(text) : std::nullopt;
    if (t == "float" || t == "double" || t == "decimal")
        return matches(text, R"(-?(\d+\.?\d*|\.\d+)([eE][-+]?\d+)?)") || text == "NaN" || text == "Infinity" || text == "-Infinity" ? std::optional(text) : std::nullopt;
    if (t == "boolean") {
        const auto value = lower(text);
        return value == "true" || value == "false" ? std::optional(value) : std::nullopt;
    }
    if (t == "uuid" || t == "timeuuid")
        return matches(text, "[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}") ? std::optional(lower(text)) : std::nullopt;
    if (t == "inet") return matches(text, "[0-9a-fA-F:.]+") ? std::optional("'" + text + "'") : std::nullopt;
    if (t == "timestamp") {
        if (matches(text, integer)) return text;
        std::unique_ptr<GTimeZone, decltype(&g_time_zone_unref)> utc(g_time_zone_new_utc(), g_time_zone_unref);
        std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> at(g_date_time_new_from_iso8601(text.c_str(), utc.get()), g_date_time_unref);
        if (!at) return std::nullopt;
        return std::to_string(g_date_time_to_unix(at.get()) * 1000 + g_date_time_get_microsecond(at.get()) / 1000);
    }
    if (t == "date") {
        if (matches(text, integer)) {
            const auto seconds = std::stoll(text);
            if (seconds <= -62135596800LL || seconds >= 253402300800LL) return std::nullopt;
            std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> day(g_date_time_new_from_unix_utc(seconds), g_date_time_unref);
            if (!day) return std::nullopt;
            std::unique_ptr<char, decltype(&g_free)> printed(g_date_time_format(day.get(), "%Y-%m-%d"), g_free);
            return "'" + std::string(printed.get()) + "'";
        }
        return matches(text, R"(-?\d{1,9}-\d{2}-\d{2})") ? std::optional("'" + text + "'") : std::nullopt;
    }
    if (t == "time") return matches(text, integer) ? std::optional(text) : matches(text, R"(\d{2}:\d{2}:\d{2}(\.\d{1,9})?)") ? std::optional("'" + text + "'") : std::nullopt;
    if (t == "blob") {
        std::smatch blob;
        if (std::regex_match(text, blob, std::regex(R"(0x([0-9A-Fa-f]*) · \d+ bytes?)"))) return "0x" + blob[1].str();
        return std::nullopt;
    }
    return std::nullopt;
}

// The statement that reads one row's write times and TTLs by its primary key, from the values the result shows.
// value gives a column's shown text, or nullopt when the result has no such column.
inline Plan lookup(const std::string& keyspace, const CqlModel::Model& model, const std::function<std::optional<std::string>(const std::string&)>& value) {
    Plan plan;
    std::vector<std::string> conditions, shown;
    auto key = model.partition();
    for (const auto& c : model.clustering()) key.push_back(c);
    for (const auto& c : key) {
        const auto text = value(c.name);
        if (!text) { plan.problem = "This result doesn't include " + c.name + ", part of " + model.table + "'s primary key, so the row can't be found again. Browse the table or select every key column."; return plan; }
        if (*text == "NULL") { plan.problem = c.name + " is empty in this result, so the row can't be found by its key."; return plan; }
        const auto shownLiteral = literal(c.type, *text);
        if (!shownLiteral) { plan.problem = c.name + " is a " + c.type + ", and its value as shown can't be used to find the row again."; return plan; }
        conditions.push_back(quote(c.name) + " = " + *shownLiteral);
        shown.push_back(c.name + " = " + *text);
        plan.others.push_back({c.name, c.kind == "partition_key" ? "Partition key" : "Clustering", c.type, *text, std::nullopt, std::nullopt,
            "Part of the primary key; key columns carry no write time of their own."});
    }
    plan.key = CqlCluster::joined(shown);
    auto rest = model.statics();
    for (const auto& c : model.regular()) rest.push_back(c);
    for (const auto& c : rest) {
        const auto why = unreadable(c.type);
        if (!why.empty()) plan.others.push_back({c.name, c.kind == "static" ? "Static" : "Regular", c.type, value(c.name).value_or(""), std::nullopt, std::nullopt, why});
        else plan.read.push_back(c);
    }
    if (plan.read.empty()) { plan.problem = model.table + " has no columns with a write time of their own."; return plan; }
    std::vector<std::string> selected;
    for (const auto& c : plan.read) selected.push_back("WRITETIME(" + quote(c.name) + "), TTL(" + quote(c.name) + "), " + quote(c.name));
    plan.statement = "SELECT " + CqlCluster::joined(selected) + " FROM " + quote(keyspace) + "." + quote(model.table) + " WHERE " + CqlCluster::joined(conditions, " AND ");
    return plan;
}

// "2023-11-14 22:13:20 UTC" from microseconds since 1970, or the raw number when it isn't a plausible time.
inline std::string written(long long micros) {
    if (micros <= 0 || micros >= 253402300800000000LL) return std::to_string(micros) + " (not microseconds since 1970)";
    std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> at(g_date_time_new_from_unix_utc(micros / 1000000), g_date_time_unref);
    std::unique_ptr<char, decltype(&g_free)> text(g_date_time_format(at.get(), "%Y-%m-%d %H:%M:%S UTC"), g_free);
    return text.get();
}

inline std::string age(long long micros, long long now) { return micros > 0 && now >= micros ? ServerFacts::uptime((now - micros) / 1e6) + " ago" : ""; }

inline std::string left(std::optional<int> ttl) { return ttl ? ServerFacts::uptime(*ttl) + " left" : "No TTL"; }

// One line for a cell: when it was written and how long it has left, or why it has neither.
inline std::string describe(const Cell& cell, long long now) {
    if (!cell.note.empty()) return cell.note;
    if (!cell.writeTime) return "No value, so no write time.";
    return "Written " + written(*cell.writeTime) + " (" + age(*cell.writeTime, now) + ") · " + left(cell.ttl);
}

inline long long now() { return g_get_real_time() / 1000 * 1000; }

inline InsightReport report(const std::string& table, const std::string& key, const std::vector<Cell>& cells, long long nowMicros) {
    const Cell *newest = nullptr, *oldest = nullptr;
    int expiring = 0;
    for (const auto& c : cells) {
        if (c.ttl) ++expiring;
        if (!c.writeTime) continue;
        if (!newest || *c.writeTime > *newest->writeTime) newest = &c;
        if (!oldest || *c.writeTime < *oldest->writeTime) oldest = &c;
    }
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"Table", table}, {"Row", key}, {"Newest write", newest ? newest->column + ": " + written(*newest->writeTime) : ""},
        {"Oldest write", oldest && oldest != newest ? oldest->column + ": " + written(*oldest->writeTime) : ""},
        {"Cells with a TTL", expiring > 0 ? CqlTrace::grouped(expiring) : "None"}});
    auto rows = Figures::table({"Column", "Kind", "Type", "Value", "Written", "Age", "TTL", "Note"});
    for (const auto& c : cells)
        Figures::addRow(rows, {c.column, c.kind, c.type, c.value, c.writeTime ? written(*c.writeTime) : "", c.writeTime ? age(*c.writeTime, nowMicros) : "",
            !c.note.empty() || !c.writeTime ? "" : left(c.ttl), !c.note.empty() ? c.note : !c.writeTime ? "No value, so no write time." : ""});
    result.caption = "Each cell's write time is the timestamp stored with it (microseconds since 1970, set by the client or the coordinator); the newest write wins when replicas disagree. TTL is the seconds left before the cell expires and becomes a tombstone.";
    result.sections.push_back({"Cells", "Read again by the row's primary key with WRITETIME() and TTL().", std::move(rows)});
    return result;
}

// ---- Read consistency ----

struct Level { std::string name, explanation; };

inline const std::vector<Level>& levels() {
    static const std::vector<Level> all{
        {"LOCAL_ONE", "One replica in this data center answers. The fastest read; it can miss a write that hasn't reached that replica yet."},
        {"ONE", "The first replica to answer, in any data center. Fast, and like LOCAL_ONE it can return older data."},
        {"TWO", "Two replicas must answer; the newest value of the two wins."},
        {"THREE", "Three replicas must answer; the newest value of the three wins."},
        {"LOCAL_QUORUM", "A majority of the replicas in this data center. With writes at LOCAL_QUORUM too, reads see the latest write."},
        {"QUORUM", "A majority of all replicas across data centers. Consistent with QUORUM writes, at the cost of cross-data-center latency."},
        {"ALL", "Every replica must answer. The read fails if any replica is down."}};
    return all;
}

inline const std::string vectorNote = "Vector searches (ANN OF) always read at LOCAL_ONE; Cassandra refuses them at higher levels.";

inline std::string explain(const std::string& level) {
    for (const auto& l : levels()) if (l.name == level) return l.explanation;
    return "";
}
}  // namespace CqlCells
