#pragma once

#include "figures.hpp"
#include "mysql_health.hpp"

#include <json-glib/json-glib.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <string>
#include <vector>

// The MySQL and MariaDB extras (README, MySQL and MariaDB extras): column histograms, time travel over a
// system-versioned table, replication, schema objects and activity. Each part is read in the workspace's read-only
// transaction; this file turns what was read into reports and draws their figures, which only these views use.
namespace MySqlExtras {
inline std::string ident(const std::string& name) {
    std::string value = "`";
    for (char ch : name) { if (ch == '`') value += '`'; value += ch; }
    return value + '`';
}
inline std::string n(long long value) { return MySqlHealth::grouped(value); }
// "12.5%", "0.25%": one decimal from 10%, two below, as the other editions write it.
inline std::string percent(double share) {
    auto text = Figures::format(share >= .1 || share == 0 ? "%.1f" : "%.2f", share * 100);
    while (text.find('.') != std::string::npos && (text.back() == '0' || text.back() == '.')) {
        const bool dot = text.back() == '.';
        text.pop_back();
        if (dot) break;
    }
    return text + "%";
}
inline std::string shortText(const std::string& text, size_t length) {
    auto single = MySqlHealth::shortText(text, 1'000'000);
    if (g_utf8_strlen(single.c_str(), -1) <= static_cast<glong>(length)) return single;
    const auto end = g_utf8_offset_to_pointer(single.c_str(), static_cast<glong>(length));
    return std::string(single.c_str(), static_cast<size_t>(end - single.c_str())) + "…";
}
inline bool startsWith(const std::string& text, const std::string& prefix) { return text.rfind(prefix, 0) == 0; }
inline bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// Major and minor version numbers from text such as 8.4.3 or 11.8.2-MariaDB, or (0, 0).
inline std::pair<int, int> versionNumber(const std::string& version) {
    std::smatch match;
    static const std::regex pattern(R"((\d+)\.(\d+))");
    if (!std::regex_search(version, match, pattern)) return {0, 0};
    return {std::stoi(match[1].str()), std::stoi(match[2].str())};
}

// ---- Column histograms ----

// One bucket: the values it covers, its share of the table's rows, and its distinct values (-1 when unknown).
struct Bucket { std::string from, to; double share = 0; long long distinct = -1; };

struct Histogram {
    std::string table, column, type;
    std::vector<Bucket> buckets;
    std::string sampling, updated;
    double nulls = 0;
    int requested = 0;
    std::string dataType;
    std::string name() const { return table + "." + column; }
};

struct HistogramReading {
    std::string version;
    bool mariaDb = false;
    std::vector<Histogram> histograms;
    // Columns of this database's tables without a histogram: table, column, data type.
    std::vector<std::array<std::string, 3>> without;
    std::map<std::string, long long> tableRows;
    // Why histograms couldn't be read, or empty.
    std::string note;
    std::string chosen;
};

inline const std::string mySqlHistogramQuery =
    "SELECT TABLE_NAME, COLUMN_NAME, HISTOGRAM FROM information_schema.COLUMN_STATISTICS "
    "WHERE SCHEMA_NAME = DATABASE() ORDER BY TABLE_NAME, COLUMN_NAME LIMIT 1000";
// MariaDB's histograms; the older binary types come back as hex so they survive the text protocol.
inline const std::string mariaDbHistogramQuery =
    "SELECT table_name, column_name, COALESCE(hist_type, ''), IF(hist_type = 'JSON_HB', CONVERT(histogram USING utf8mb4), HEX(histogram)), "
    "COALESCE(min_value, ''), COALESCE(max_value, ''), COALESCE(nulls_ratio, 0), COALESCE(hist_size, 0) "
    "FROM mysql.column_stats WHERE db_name = DATABASE() ORDER BY table_name, column_name LIMIT 1000";
inline const std::string histogramColumnQuery =
    "SELECT c.TABLE_NAME, c.COLUMN_NAME, c.DATA_TYPE FROM information_schema.COLUMNS c JOIN information_schema.TABLES t "
    "ON t.TABLE_SCHEMA = c.TABLE_SCHEMA AND t.TABLE_NAME = c.TABLE_NAME AND t.TABLE_TYPE IN ('BASE TABLE', 'SYSTEM VERSIONED') "
    "WHERE c.TABLE_SCHEMA = DATABASE() ORDER BY c.TABLE_NAME, c.ORDINAL_POSITION LIMIT 2000";
inline const std::string tableRowsQuery =
    "SELECT TABLE_NAME, COALESCE(TABLE_ROWS, 0) FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_TYPE IN ('BASE TABLE', 'SYSTEM VERSIONED')";

struct Json {
    std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser{json_parser_new(), g_object_unref};
    JsonNode* root = nullptr;
    explicit Json(const std::string& text) {
        if (!json_parser_load_from_data(parser.get(), text.data(), static_cast<gssize>(text.size()), nullptr))
            throw std::invalid_argument("The histogram isn't valid JSON.");
        root = json_parser_get_root(parser.get());
        if (!root || !JSON_NODE_HOLDS_OBJECT(root)) throw std::invalid_argument("The histogram isn't a JSON object.");
    }
    JsonObject* object() const { return json_node_get_object(root); }
};

inline std::string jsonText(JsonNode* node) {
    if (!node || JSON_NODE_HOLDS_NULL(node)) return "NULL";
    if (!JSON_NODE_HOLDS_VALUE(node)) return "";
    const auto type = json_node_get_value_type(node);
    if (type == G_TYPE_STRING) return json_node_get_string(node);
    if (type == G_TYPE_INT64) return std::to_string(json_node_get_int(node));
    if (type == G_TYPE_BOOLEAN) return json_node_get_boolean(node) ? "true" : "false";
    char text[G_ASCII_DTOSTR_BUF_SIZE];
    return g_ascii_dtostr(text, sizeof text, json_node_get_double(node));
}
inline double jsonNumber(JsonNode* node) {
    if (!node || !JSON_NODE_HOLDS_VALUE(node)) return 0;
    const auto type = json_node_get_value_type(node);
    return type == G_TYPE_INT64 ? static_cast<double>(json_node_get_int(node)) : type == G_TYPE_DOUBLE ? json_node_get_double(node) : 0;
}
inline bool jsonIsNumber(JsonNode* node) {
    return node && JSON_NODE_HOLDS_VALUE(node) && (json_node_get_value_type(node) == G_TYPE_INT64 || json_node_get_value_type(node) == G_TYPE_DOUBLE);
}
inline JsonNode* member(JsonObject* object, const char* name) { return json_object_has_member(object, name) ? json_object_get_member(object, name) : nullptr; }

inline std::string hex(const std::string& bytes) {
    constexpr char digits[] = "0123456789ABCDEF";
    std::string text;
    for (unsigned char byte : bytes) { text += digits[byte >> 4]; text += digits[byte & 15]; }
    return text;
}

// A histogram value: MySQL writes strings and dates as base64:typeNN:… and numbers as they are.
inline std::string histogramValue(JsonNode* node) {
    if (node && JSON_NODE_HOLDS_VALUE(node) && json_node_get_value_type(node) == G_TYPE_STRING) {
        const std::string text = json_node_get_string(node);
        if (!startsWith(text, "base64:")) return text;
        const auto colon = text.find(':', 7);
        if (colon == std::string::npos) return text;
        gsize length = 0;
        std::unique_ptr<guchar, decltype(&g_free)> decoded(g_base64_decode(text.c_str() + colon + 1, &length), g_free);
        std::string value(reinterpret_cast<const char*>(decoded.get()), length);
        const bool control = std::ranges::any_of(value, [](char ch) { return static_cast<unsigned char>(ch) < 32 && ch != '\t' && ch != '\n'; });
        return control || !g_utf8_validate(value.data(), static_cast<gssize>(value.size()), nullptr) ? "0x" + hex(value) : value;
    }
    return jsonText(node);
}

// A MySQL histogram from information_schema.COLUMN_STATISTICS: equi-height buckets are [lower, upper, cumulative
// frequency, distinct values] and singleton buckets [value, cumulative frequency].
inline Histogram parseMySql(const std::string& table, const std::string& column, const std::string& json) {
    const Json document(json);
    auto root = document.object();
    auto text = [&](const char* name) { auto node = member(root, name); return node ? (JSON_NODE_HOLDS_VALUE(node) && json_node_get_value_type(node) == G_TYPE_STRING ? json_node_get_string(node) : jsonText(node)) : std::string(); };
    Histogram result{table, column, text("histogram-type"), {}, "", text("last-updated"), jsonNumber(member(root, "null-values")),
        static_cast<int>(jsonNumber(member(root, "number-of-buckets-specified"))), text("data-type")};
    double previous = 0;
    if (auto list = member(root, "buckets"); list && JSON_NODE_HOLDS_ARRAY(list)) {
        auto array = json_node_get_array(list);
        for (guint i = 0; i < json_array_get_length(array); ++i) {
            auto bucket = json_array_get_element(array, i);
            if (!JSON_NODE_HOLDS_ARRAY(bucket)) continue;
            auto parts = json_node_get_array(bucket);
            const auto count = json_array_get_length(parts);
            if (result.type == "singleton" && count >= 2) {
                const double cumulative = jsonNumber(json_array_get_element(parts, 1));
                const auto value = histogramValue(json_array_get_element(parts, 0));
                result.buckets.push_back({value, value, std::max(0.0, cumulative - previous), 1});
                previous = cumulative;
            } else if (count >= 4) {
                const double cumulative = jsonNumber(json_array_get_element(parts, 2));
                result.buckets.push_back({histogramValue(json_array_get_element(parts, 0)), histogramValue(json_array_get_element(parts, 1)),
                    std::max(0.0, cumulative - previous), static_cast<long long>(jsonNumber(json_array_get_element(parts, 3)))});
                previous = cumulative;
            }
        }
    }
    if (auto rate = member(root, "sampling-rate"); jsonIsNumber(rate)) result.sampling = percent(jsonNumber(rate)) + " of rows";
    return result;
}

// A MariaDB histogram from mysql.column_stats. JSON_HB (10.8+) lists each bucket's start, share and distinct values;
// SINGLE_PREC_HB and DOUBLE_PREC_HB store bucket edges as fractions of the range from min to max, one or two bytes
// each, with an equal share of the rows in every bucket.
inline Histogram parseMariaDb(const std::string& table, const std::string& column, const std::string& type, const std::string& histogram,
    const std::string& min, const std::string& max, double nulls, const std::string& sampling) {
    Histogram result{table, column, type, {}, sampling, "", nulls, 0, ""};
    if (type == "JSON_HB") {
        const Json document(histogram);
        auto root = document.object();
        if (auto at = member(root, "collected_at")) result.updated = jsonText(at);
        if (auto list = member(root, "histogram_hb"); list && JSON_NODE_HOLDS_ARRAY(list)) {
            auto array = json_node_get_array(list);
            const auto count = json_array_get_length(array);
            for (guint i = 0; i < count; ++i) {
                auto item = json_array_get_element(array, i);
                if (!JSON_NODE_HOLDS_OBJECT(item)) continue;
                auto object = json_node_get_object(item);
                const auto start = member(object, "start") ? histogramValue(member(object, "start")) : "";
                std::string end = max;
                if (auto e = member(object, "end")) end = histogramValue(e);
                else if (i + 1 < count && JSON_NODE_HOLDS_OBJECT(json_array_get_element(array, i + 1)))
                    if (auto next = member(json_node_get_object(json_array_get_element(array, i + 1)), "start")) end = histogramValue(next);
                const auto size = member(object, "size");
                const auto ndv = member(object, "ndv");
                result.buckets.push_back({start, end, (jsonIsNumber(size) ? jsonNumber(size) : 0) * (1 - nulls),
                    jsonIsNumber(ndv) ? static_cast<long long>(jsonNumber(ndv)) : -1});
            }
        }
    } else if ((type == "SINGLE_PREC_HB" || type == "DOUBLE_PREC_HB") && histogram.size() % 2 == 0) {
        std::vector<unsigned> bytes;
        for (size_t i = 0; i + 1 < histogram.size(); i += 2) {
            const int high = g_ascii_xdigit_value(histogram[i]), low = g_ascii_xdigit_value(histogram[i + 1]);
            if (high < 0 || low < 0) { bytes.clear(); break; }
            bytes.push_back(static_cast<unsigned>(high * 16 + low));
        }
        const size_t width = type == "SINGLE_PREC_HB" ? 1 : 2;
        const double scale = width == 1 ? 255.0 : 65535.0;
        std::vector<double> edges{0};
        for (size_t i = 0; i + width <= bytes.size(); i += width) edges.push_back((width == 1 ? bytes[i] : bytes[i] | bytes[i + 1] << 8) / scale);
        edges.push_back(1);
        const auto low = ServerFacts::number(min), high = ServerFacts::number(max);
        auto at = [&](double fraction) -> std::string {
            if (fraction == 0) return min;
            if (fraction == 1) return max;
            if (low && high) return Figures::format("%.6g", *low + fraction * (*high - *low));
            return percent(fraction) + " of the range";
        };
        const double share = (1 - nulls) / static_cast<double>(edges.size() - 1);
        for (size_t i = 0; i + 1 < edges.size(); ++i) result.buckets.push_back({at(edges[i]), at(edges[i + 1]), share, -1});
    }
    result.requested = static_cast<int>(result.buckets.size());
    return result;
}

// The statement that would build a histogram for a column; DB Cowboy only shows it.
inline std::string createHistogram(bool mariaDb, const std::string& table, const std::string& column) {
    return mariaDb ? "ANALYZE TABLE " + ident(table) + " PERSISTENT FOR COLUMNS (" + ident(column) + ") INDEXES ();"
        : "ANALYZE TABLE " + ident(table) + " UPDATE HISTOGRAM ON " + ident(column) + " WITH 32 BUCKETS;";
}

// Whether the server can keep a histogram for a column of this type (MySQL has none for JSON or spatial columns).
inline bool histogrammable(bool mariaDb, const std::string& dataType) {
    static const std::set<std::string> never{"json", "geometry", "point", "linestring", "polygon", "multipoint", "multilinestring",
        "multipolygon", "geometrycollection", "vector"};
    static const std::set<std::string> blobs{"blob", "tinyblob", "mediumblob", "longblob"};
    return !never.contains(dataType) && (mariaDb || !blobs.contains(dataType));
}

// The histogram as columns, one per bucket, each as tall as its share of the rows; the lowest value of each bucket is
// written under it. Its own layout: no other view draws vertical bars.
inline Figure histogramColumns(const std::vector<Bucket>& buckets, long long rows, double width = 860, double height = 250) {
    constexpr double left = 52, top = 16, bottom = 30, right = 12;
    Figure figure{width, height, {}};
    const double plotWidth = width - left - right, plotHeight = height - top - bottom;
    double most = 1e-9;
    for (const auto& b : buckets) most = std::max(most, b.share);
    if (buckets.empty()) most = 1;
    for (int tick = 0; tick <= 2; ++tick) {
        const double y = top + plotHeight - plotHeight * tick / 2;
        figure.marks.push_back({"Line", left, y, plotWidth, 0, "line"});
        figure.marks.push_back({"Text", 0, y - 7, left - 6, 0, "muted", percent(most * tick / 2), "", "", 10});
    }
    const double slot = plotWidth / static_cast<double>(std::max<size_t>(1, buckets.size()));
    const int every = std::max(1, static_cast<int>(std::ceil(70 / slot)));
    for (size_t i = 0; i < buckets.size(); ++i) {
        const auto& bucket = buckets[i];
        const double h = bucket.share / most * plotHeight, x = left + static_cast<double>(i) * slot;
        const auto range = bucket.from == bucket.to ? bucket.from : bucket.from + " to " + bucket.to;
        const auto tip = range + " · " + percent(bucket.share) + " of rows" +
            (rows > 0 ? " (about " + n(std::llround(bucket.share * static_cast<double>(rows))) + ")" : "") +
            (bucket.distinct >= 0 ? " · " + n(bucket.distinct) + " distinct" : "");
        figure.marks.push_back({"Rect", x + slot * .1, top + plotHeight - h, std::max(1.0, slot * .8), std::max(1.0, h), Figures::series(0), "", std::to_string(i), tip});
        if (static_cast<int>(i) % every == 0)
            figure.marks.push_back({"Label", x, top + plotHeight + 6, slot * every, 0, "muted",
                shortText(bucket.from, static_cast<size_t>(std::max(4, static_cast<int>(slot * every / 7)))), "", tip, 10});
    }
    return figure;
}

inline InsightReport histogramReport(const HistogramReading& reading) {
    const Histogram* chosen = nullptr;
    for (const auto& h : reading.histograms) if (h.name() == reading.chosen) chosen = &h;
    if (!chosen && !reading.histograms.empty()) chosen = &reading.histograms.front();
    const long long rows = chosen && reading.tableRows.contains(chosen->table) ? reading.tableRows.at(chosen->table) : 0;
    std::string distinct;
    if (chosen && std::ranges::none_of(chosen->buckets, [](const Bucket& b) { return b.distinct < 0; })) {
        long long sum = 0;
        for (const auto& b : chosen->buckets) sum += b.distinct;
        distinct = n(sum);
    }
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"Server", reading.version},
        {"Histograms", !reading.note.empty() && reading.histograms.empty() ? "" : n(static_cast<long long>(reading.histograms.size()))},
        {"Column", chosen ? chosen->name() : ""},
        {"Histogram type", chosen ? chosen->type + (chosen->dataType.empty() ? "" : " · " + chosen->dataType + " values") : ""},
        {"Buckets", chosen ? n(static_cast<long long>(chosen->buckets.size())) +
            (chosen->requested > 0 && chosen->requested != static_cast<int>(chosen->buckets.size()) ? " of " + n(chosen->requested) + " requested" : "") : ""},
        {"Sampling rate", chosen ? chosen->sampling : ""},
        {"Last analyzed", chosen ? (chosen->updated.empty() ? "Not recorded for this histogram type" : chosen->updated) : ""},
        {"Null values", chosen ? percent(chosen->nulls) : ""},
        {"Distinct values", distinct},
        {"Rows (estimate)", chosen && rows > 0 ? n(rows) : ""}});
    auto buckets = Figures::table({"Bucket", "From", "To", "Share of rows", "Rows (estimate)", "Distinct values", "Cumulative"});
    double cumulative = 0;
    if (chosen)
        for (size_t i = 0; i < chosen->buckets.size(); ++i) {
            const auto& b = chosen->buckets[i];
            cumulative += b.share;
            Figures::addRow(buckets, {std::to_string(i + 1), b.from, b.to, percent(b.share), rows > 0 ? n(std::llround(b.share * static_cast<double>(rows))) : "",
                b.distinct >= 0 ? n(b.distinct) : "", percent(cumulative)});
        }
    auto all = Figures::table({"Table", "Column", "Type", "Buckets", "Sampling rate", "Last analyzed"});
    for (const auto& h : reading.histograms) Figures::addRow(all, {h.table, h.column, h.type, n(static_cast<long long>(h.buckets.size())), h.sampling, h.updated});
    auto without = Figures::table({"Table", "Column", "Data type", "To create one"});
    for (const auto& [table, column, type] : reading.without) Figures::addRow(without, {table, column, type, createHistogram(reading.mariaDb, table, column)});
    const std::string how = reading.mariaDb
        ? "MariaDB builds histograms with ANALYZE TABLE … PERSISTENT FOR COLUMNS (…) INDEXES (); histogram_type and histogram_size set their kind and size, and the optimizer uses them when use_stat_tables allows it and optimizer_use_condition_selectivity is 3 or more."
        : "MySQL builds histograms with ANALYZE TABLE … UPDATE HISTOGRAM ON … WITH n BUCKETS (MySQL 8.0 or later) and drops them with DROP HISTOGRAM.";
    if (!chosen) result.caption = !reading.note.empty() ? reading.note : "No column in this database has a histogram yet. " + how + " DB Cowboy is read-only, so run it from a client that writes.";
    else result.caption = chosen->name() + ": each column is a bucket, as tall as its share of the rows; its lowest value is written under it. " +
        std::string(chosen->type == "singleton" ? "A singleton histogram has one bucket per distinct value."
            : "Equal-height buckets hold about the same share of rows, so narrow value ranges mark common values.");
    if (chosen && !chosen->buckets.empty()) result.figure = histogramColumns(chosen->buckets, rows);
    result.sections.push_back({"Buckets", !chosen ? (!reading.note.empty() ? reading.note : "Choose a column with a histogram.") : "The buckets of " + chosen->name() + ", lowest values first.", std::move(buckets)});
    result.sections.push_back({"Histograms", !reading.note.empty() ? reading.note : "Every histogram in this database.", std::move(all)});
    result.sections.push_back({"Without a histogram", reading.without.empty() ? "Every column that can have a histogram has one."
        : how + " The statements below are shown, not run: DB Cowboy is read-only.", std::move(without)});
    return result;
}

// ---- Time travel ----

struct Change { std::string moment; long long offset = 0; };

struct TimeTravelReading {
    std::string version;
    bool mariaDb = false;
    std::vector<std::string> tables;
    std::string table, start, end, earliest, now;
    long long span = 0;
    // Every moment a row began or stopped being current, with its offset from the earliest in microseconds.
    std::vector<Change> changes;
    std::string moment;
    double fraction = 0;
    long long count = 0, currentCount = 0;
    std::optional<Result> rows;
    std::string note;
};

// The moment format both servers write and read back: 2024-06-01 00:00:00.000000.
inline constexpr const char* momentFormat = "%Y-%m-%d %H:%i:%s.%f";

// Whether text is a moment as the server formats it, safe to use as a literal.
inline bool isMoment(const std::string& text) {
    static const std::regex pattern(R"(^\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}(\.\d{1,6})?$)");
    return std::regex_match(text, pattern);
}

// The offset in microseconds for a slider position between 0 and 1 over a span.
inline long long offset(double fraction, long long span) {
    return std::llround(std::clamp(std::isfinite(fraction) ? fraction : 1.0, 0.0, 1.0) * static_cast<double>(std::max(0LL, span)));
}

// The history as a slider: a line from the earliest row_start to now, a tick at every change (click one to go there),
// and a dot at the chosen moment.
inline Figure timeTravelLine(const TimeTravelReading& reading, double width = 860) {
    constexpr double left = 20, right = 20, line = 34;
    Figure figure{width, line + 34, {}};
    const double span = std::max(1.0, static_cast<double>(reading.span)), length = width - left - right;
    auto x = [&](long long offset) { return left + std::clamp(static_cast<double>(offset) / span, 0.0, 1.0) * length; };
    figure.marks.push_back({"Rect", left, line - 2, length, 4, "track"});
    for (size_t i = 0; i < reading.changes.size(); ++i)
        figure.marks.push_back({"Rect", x(reading.changes[i].offset) - 3, line - 9, 6, 18, "strong", "", "change:" + std::to_string(i),
            "A change at " + reading.changes[i].moment + ". Click to see the table then."});
    const double at = left + std::clamp(reading.fraction, 0.0, 1.0) * length;
    figure.marks.push_back({"Dot", at - 7, line - 7, 14, 14, "accent", "", "", "Showing the table as of " + reading.moment});
    figure.marks.push_back({"Label", std::clamp(at - 120, 0.0, width - 240), 4, 240, 0, "ink", reading.moment, "", "", 11, true});
    figure.marks.push_back({"Text", left, line + 14, 260, 0, "muted", "Earliest · " + reading.earliest, "", "", 10});
    figure.marks.push_back({"Text", width - right - 200, line + 14, 200, 0, "muted", "Now · " + reading.now, "", "", 10});
    return figure;
}

inline InsightReport timeTravelReport(const TimeTravelReading& reading) {
    InsightReport result;
    const bool shown = reading.rows.has_value();
    result.facts = ServerFacts::kept({
        {"Server", reading.version},
        {"Versioned tables", reading.mariaDb ? n(static_cast<long long>(reading.tables.size())) : ""},
        {"Table", reading.table},
        {"As of", reading.moment},
        {"Rows then", shown ? n(reading.count) : ""},
        {"Rows now", shown ? n(reading.currentCount) : ""},
        {"History from", reading.earliest},
        {"Changes recorded", shown ? n(static_cast<long long>(reading.changes.size())) + (reading.changes.size() >= 1000 ? "+" : "") : ""},
        {"Period columns", reading.start.empty() ? "" : reading.start + ", " + reading.end}});
    result.caption = !shown ? reading.note
        : "Drag the slider to a moment between the earliest row_start and now, or click a tick to jump to a change. The rows below are " +
          ident(reading.table) + " FOR SYSTEM_TIME AS OF TIMESTAMP '" + reading.moment + "'.";
    if (shown) result.figure = timeTravelLine(reading);
    auto changes = Figures::table({"Moment", "Offset from the earliest"});
    for (const auto& change : reading.changes) Figures::addRow(changes, {change.moment, Figures::micros(static_cast<double>(change.offset))});
    result.sections.push_back({"Rows as of", !shown ? reading.note : n(reading.count) + " rows were current at " + reading.moment +
        (reading.rows->truncated ? "; the first 200 are shown." : "."), shown ? *reading.rows : Figures::table({"Rows"})});
    result.sections.push_back({"Changes", !shown ? reading.note : "Every moment a row version began or ended, earliest first.", std::move(changes)});
    return result;
}

// ---- Replication ----

// One replication channel this server reads from (MariaDB calls it a connection).
struct Channel { std::string name, source, io, sql, lag, gtid, state, ioError, sqlError; };

struct ReplicationReading {
    std::string version;
    bool mariaDb = false;
    std::map<std::string, std::string> variables;
    std::optional<std::vector<Channel>> channels;
    std::string channelNote;
    std::optional<Result> replicas;
    std::string replicaNote;
    std::optional<Result> binaryLog;
    std::string binaryLogNote;
    std::map<std::string, std::string> wsrep;
    bool galera() const { return wsrep.contains("wsrep_on") && (wsrep.at("wsrep_on") == "ON" || wsrep.at("wsrep_on") == "1"); }
    std::string get(const std::string& name) const { return variables.contains(name) ? variables.at(name) : ""; }
};

// The channels from SHOW REPLICA STATUS (MySQL) or SHOW ALL SLAVES STATUS (MariaDB), read by column name so either
// server's names work: Source_* and Replica_* on MySQL 8.0.22+, Master_* and Slave_* elsewhere.
inline std::vector<Channel> channels(const Result& status) {
    std::vector<Channel> result;
    for (size_t row = 0; row < status.rows.size(); ++row) {
        auto get = [&](std::initializer_list<const char*> names) -> std::string {
            for (const auto* name : names)
                for (size_t column = 0; column < status.columns.size(); ++column)
                    if (status.columns[column] == name) return status.isNull(row, column) ? "" : status.rows[row][column];
            return "";
        };
        auto join = [](const std::string& number, const std::string& message) {
            return message.empty() ? "" : number.empty() || number == "0" ? message : number + ": " + message;
        };
        const auto host = get({"Source_Host", "Master_Host"}), port = get({"Source_Port", "Master_Port"});
        const auto gtid = get({"Executed_Gtid_Set", "Gtid_Slave_Pos"}), received = get({"Retrieved_Gtid_Set", "Gtid_IO_Pos"});
        std::string position;
        if (!received.empty()) position = "received " + received;
        if (!gtid.empty()) position += (position.empty() ? "" : " · ") + std::string("applied ") + gtid;
        std::erase(position, '\n');
        result.push_back({get({"Channel_Name", "Connection_name"}), host + (!port.empty() && port != "3306" ? ":" + port : ""),
            get({"Replica_IO_Running", "Slave_IO_Running"}), get({"Replica_SQL_Running", "Slave_SQL_Running"}),
            get({"Seconds_Behind_Source", "Seconds_Behind_Master"}), position, get({"Replica_SQL_Running_State", "Slave_SQL_Running_State"}),
            join(get({"Last_IO_Errno"}), get({"Last_IO_Error"})), join(get({"Last_SQL_Errno"}), get({"Last_SQL_Error"}))});
    }
    return result;
}

inline bool healthy(const Channel& channel) { return channel.io == "Yes" && channel.sql == "Yes" && channel.ioError.empty() && channel.sqlError.empty(); }

// The server's part in replication, from what could be read.
inline std::string role(const ReplicationReading& reading) {
    std::vector<std::string> parts;
    if (reading.galera())
        parts.push_back("Galera node (" + (reading.wsrep.contains("wsrep_cluster_size") ? reading.wsrep.at("wsrep_cluster_size") : std::string("?")) + " in the cluster)");
    if (reading.channels && !reading.channels->empty()) {
        std::vector<std::string> sources;
        for (const auto& c : *reading.channels) if (std::ranges::find(sources, c.source) == sources.end()) sources.push_back(c.source);
        std::string list;
        for (const auto& s : sources) list += (list.empty() ? "" : ", ") + s;
        parts.push_back("Replica of " + list);
    }
    const auto logBin = reading.get("log_bin");
    if (reading.replicas && !reading.replicas->rows.empty())
        parts.push_back("Source for " + n(static_cast<long long>(reading.replicas->rows.size())) + (reading.replicas->rows.size() == 1 ? " replica" : " replicas"));
    else if ((logBin == "1" || logBin == "ON") && !(reading.channels && !reading.channels->empty()))
        parts.push_back(reading.replicas ? "Writes a binary log; no replica is connected" : "Writes a binary log, so it can be a source");
    if (parts.empty())
        return !reading.channels ? "Not a source (no binary log); whether it is a replica needs the privilege below" : "Standalone: not a replica, and no binary log";
    std::string joined;
    for (const auto& p : parts) joined += (joined.empty() ? "" : "; ") + p;
    return joined;
}

inline std::string field(const Result& table, size_t row, std::initializer_list<const char*> names) {
    for (const auto* name : names)
        for (size_t column = 0; column < table.columns.size(); ++column)
            if (table.columns[column] == name && !table.isNull(row, column) && !table.rows[row][column].empty()) return table.rows[row][column];
    return "";
}

// Replication as a picture: the sources this server reads from on the left, this server in the middle, and the
// replicas reading from it on the right. Copper marks a channel that is stopped or has an error.
inline Figure topology(const ReplicationReading& reading, double width = 860) {
    constexpr double boxWidth = 190, boxHeight = 46, gap = 16, top = 8;
    const std::vector<Channel> none;
    const auto& sources = reading.channels ? *reading.channels : none;
    const size_t replicaCount = reading.replicas ? reading.replicas->rows.size() : 0;
    const double rows = static_cast<double>(std::max<size_t>(1, std::max(sources.size(), replicaCount)));
    Figure figure{width, top * 2 + rows * (boxHeight + gap), {}};
    const double middle = (width - boxWidth) / 2, selfY = (figure.height - boxHeight) / 2;
    auto box = [&](double x, double y, const std::string& role, const std::string& title, const std::string& detail, const std::string& tip) {
        figure.marks.push_back({"Rect", x, y, boxWidth, boxHeight, role, "", "", tip});
        figure.marks.push_back({"Text", x + 10, y + 6, boxWidth - 20, 0, "on", title, "", tip, 12, true});
        figure.marks.push_back({"Text", x + 10, y + 24, boxWidth - 20, 0, "on", detail, "", tip, 11});
    };
    for (size_t i = 0; i < sources.size(); ++i) {
        const auto& c = sources[i];
        const double y = top + static_cast<double>(i) * (boxHeight + gap) + (rows - static_cast<double>(sources.size())) * (boxHeight + gap) / 2;
        const bool ok = healthy(c);
        const auto lag = c.lag.empty() ? std::string("lag unknown") : c.lag + " s behind";
        figure.marks.push_back({"Line", 20 + boxWidth, y + boxHeight / 2, middle - 20 - boxWidth, selfY - y, ok ? "strong" : "accent", "", "", lag});
        figure.marks.push_back({"Text", 26 + boxWidth, y + boxHeight / 2 - 16, middle - 32 - boxWidth, 0, ok ? "muted" : "accent", lag, "", "", 10});
        box(20, y, ok ? "teal" : "accent", c.source.empty() ? "Source" : c.source, (c.name.empty() ? "" : c.name + " · ") + "IO " + c.io + ", SQL " + c.sql,
            c.source + ": IO thread " + c.io + ", SQL thread " + c.sql + ", " + lag + (c.ioError.empty() ? "" : " · " + c.ioError) + (c.sqlError.empty() ? "" : " · " + c.sqlError));
    }
    const auto readOnly = reading.get("read_only");
    box(middle, selfY, "series:1", "This server" + (reading.get("server_id").empty() ? "" : " · id " + reading.get("server_id")),
        readOnly == "1" || readOnly == "ON" ? "read only" : "accepts writes", role(reading));
    for (size_t i = 0; i < replicaCount; ++i) {
        const double y = top + static_cast<double>(i) * (boxHeight + gap) + (rows - static_cast<double>(replicaCount)) * (boxHeight + gap) / 2;
        const auto host = field(*reading.replicas, i, {"Host"});
        figure.marks.push_back({"Line", middle + boxWidth, selfY + boxHeight / 2, width - 20 - boxWidth - middle - boxWidth, y - selfY, "strong"});
        box(width - 20 - boxWidth, y, "series:0", "Replica · id " + field(*reading.replicas, i, {"Server_Id", "Server_id"}),
            host.empty() ? "host not reported" : host, "A replica reading this server's binary log");
    }
    return figure;
}

inline InsightReport replicationReport(const ReplicationReading& reading) {
    std::string position;
    if (reading.mariaDb) {
        for (const auto& [label, name] : std::initializer_list<std::pair<const char*, const char*>>{{"binlog", "gtid_binlog_pos"}, {"current", "gtid_current_pos"}, {"replica", "gtid_slave_pos"}})
            if (!reading.get(name).empty()) position += (position.empty() ? "" : " · ") + std::string(label) + " " + reading.get(name);
    } else {
        position = reading.get("gtid_executed");
        std::erase(position, '\n');
    }
    std::optional<double> worst;
    if (reading.channels)
        for (const auto& c : *reading.channels)
            if (const auto lag = ServerFacts::number(c.lag)) worst = std::max(worst.value_or(*lag), *lag);
    const auto readOnly = reading.get("read_only"), logBin = reading.get("log_bin");
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"Role", role(reading)},
        {"Server", reading.version},
        {"Server id", reading.get("server_id")},
        {"Read only", readOnly == "1" || readOnly == "ON" ? "Yes" : readOnly.empty() ? "" : "No"},
        {"Binary log", logBin == "1" || logBin == "ON" ? "On" + (reading.get("binlog_format").empty() ? "" : " (" + reading.get("binlog_format") + ")") : logBin.empty() ? "" : "Off"},
        {"GTID mode", reading.mariaDb ? "" : reading.get("gtid_mode")},
        {"GTID position", position},
        {"Replication channels", reading.channels ? n(static_cast<long long>(reading.channels->size())) : ""},
        {"Largest lag", worst ? n(std::llround(*worst)) + " s" : ""},
        {"Connected replicas", reading.replicas ? n(static_cast<long long>(reading.replicas->rows.size())) : ""}});
    auto table = Figures::table({"Channel", "Source", "IO thread", "SQL thread", "Seconds behind", "GTID", "SQL thread state", "Last IO error", "Last SQL error"});
    if (reading.channels)
        for (const auto& c : *reading.channels)
            Figures::addRow(table, {c.name.empty() ? "(default)" : c.name, c.source, c.io, c.sql, c.lag.empty() ? "Unknown (SQL thread not running)" : c.lag,
                c.gtid, c.state, c.ioError, c.sqlError});
    auto wsrep = Figures::table({"Status", "Value"});
    for (const auto& [name, value] : reading.wsrep) Figures::addRow(wsrep, {name, value});
    const std::string monitor = reading.mariaDb ? "SLAVE MONITOR (also called REPLICA MONITOR)" : "REPLICATION CLIENT";
    result.sections.push_back({"Channels", !reading.channelNote.empty() ? reading.channelNote : reading.channels->empty()
        ? "This server is not a replica: it has no replication channels."
        : std::string("Each source this server replicates from, from ") + (reading.mariaDb ? "SHOW ALL SLAVES STATUS." : "SHOW REPLICA STATUS."), std::move(table)});
    result.sections.push_back({"Replicas", !reading.replicaNote.empty() ? reading.replicaNote : reading.replicas->rows.empty()
        ? "No replica is connected to this server."
        : std::string("Replicas connected to this server, from ") + (reading.mariaDb ? "SHOW SLAVE HOSTS." : "SHOW REPLICAS."),
        reading.replicas.value_or(Figures::table({"Server id", "Host", "Port"}))});
    result.sections.push_back({"Binary log", !reading.binaryLogNote.empty() ? reading.binaryLogNote : "The binary log file and position this server is writing, which replicas read.",
        reading.binaryLog.value_or(Figures::table({"File", "Position"}))});
    if (reading.galera()) result.sections.push_back({"Galera", "The node's wsrep status from SHOW GLOBAL STATUS LIKE 'wsrep_%'.", std::move(wsrep)});
    result.caption = !reading.channels && !reading.replicas
        ? "Reading replication needs the " + monitor + " privilege" + (reading.mariaDb ? ", and BINLOG MONITOR for the binary log." : ".")
        : "Sources this server replicates from on the left, this server in the middle, its replicas on the right. Copper marks a stopped channel or one with an error.";
    result.figure = topology(reading);
    return result;
}

// ---- Schema objects ----

struct Parameter { std::string routine; int position = 0; std::string mode, name, type; };

struct ObjectReading {
    std::string version;
    bool mariaDb = false;
    std::optional<Result> routines, triggers, events, sequences, invisible, generated, json;
    std::vector<Parameter> parameters;
    std::string routineNote, triggerNote, eventNote, sequenceNote, invisibleNote, generatedNote, jsonNote, scheduler;
};

inline const std::string routineQuery =
    "SELECT ROUTINE_NAME, ROUTINE_TYPE, COALESCE(DTD_IDENTIFIER, ''), COALESCE(ROUTINE_DEFINITION, ''), IS_DETERMINISTIC, SQL_DATA_ACCESS, "
    "SECURITY_TYPE, DEFINER, CAST(CREATED AS CHAR), CAST(LAST_ALTERED AS CHAR), COALESCE(ROUTINE_COMMENT, '') "
    "FROM information_schema.ROUTINES WHERE ROUTINE_SCHEMA = DATABASE() ORDER BY ROUTINE_TYPE, ROUTINE_NAME LIMIT 1000";
inline const std::string parameterQuery =
    "SELECT SPECIFIC_NAME, ORDINAL_POSITION, COALESCE(PARAMETER_MODE, ''), COALESCE(PARAMETER_NAME, ''), COALESCE(DTD_IDENTIFIER, '') "
    "FROM information_schema.PARAMETERS WHERE SPECIFIC_SCHEMA = DATABASE() AND ORDINAL_POSITION > 0 ORDER BY SPECIFIC_NAME, ORDINAL_POSITION LIMIT 5000";
inline const std::string triggerQuery =
    "SELECT TRIGGER_NAME, EVENT_OBJECT_TABLE, ACTION_TIMING, EVENT_MANIPULATION, ACTION_ORDER, ACTION_STATEMENT, DEFINER, CAST(CREATED AS CHAR) "
    "FROM information_schema.TRIGGERS WHERE TRIGGER_SCHEMA = DATABASE() ORDER BY EVENT_OBJECT_TABLE, ACTION_TIMING, EVENT_MANIPULATION, ACTION_ORDER LIMIT 1000";
inline const std::string eventQuery =
    "SELECT EVENT_NAME, EVENT_TYPE, COALESCE(CAST(EXECUTE_AT AS CHAR), ''), COALESCE(INTERVAL_VALUE, ''), COALESCE(INTERVAL_FIELD, ''), "
    "COALESCE(CAST(STARTS AS CHAR), ''), COALESCE(CAST(ENDS AS CHAR), ''), STATUS, ON_COMPLETION, COALESCE(CAST(LAST_EXECUTED AS CHAR), ''), "
    "EVENT_DEFINITION, DEFINER, TIME_ZONE FROM information_schema.EVENTS WHERE EVENT_SCHEMA = DATABASE() ORDER BY EVENT_NAME LIMIT 1000";
inline const std::string mySqlInvisibleQuery =
    "SELECT TABLE_NAME AS `Table`, INDEX_NAME AS `Index`, GROUP_CONCAT(COALESCE(CONCAT('`', REPLACE(COLUMN_NAME, '`', '``'), '`'), CONCAT('(', EXPRESSION, ')')) ORDER BY SEQ_IN_INDEX SEPARATOR ', ') AS `Columns`, "
    "MIN(NON_UNIQUE) = 0 AS `Unique`, INDEX_TYPE AS `Type` FROM information_schema.STATISTICS "
    "WHERE TABLE_SCHEMA = DATABASE() AND IS_VISIBLE = 'NO' GROUP BY TABLE_NAME, INDEX_NAME, INDEX_TYPE ORDER BY TABLE_NAME, INDEX_NAME LIMIT 1000";
inline const std::string mariaDbInvisibleQuery =
    "SELECT TABLE_NAME AS `Table`, INDEX_NAME AS `Index`, GROUP_CONCAT(CONCAT('`', REPLACE(COLUMN_NAME, '`', '``'), '`', IF(SUB_PART IS NULL, '', CONCAT('(', SUB_PART, ')'))) ORDER BY SEQ_IN_INDEX SEPARATOR ', ') AS `Columns`, "
    "MIN(NON_UNIQUE) = 0 AS `Unique`, INDEX_TYPE AS `Type` FROM information_schema.STATISTICS "
    "WHERE TABLE_SCHEMA = DATABASE() AND IGNORED = 'YES' GROUP BY TABLE_NAME, INDEX_NAME, INDEX_TYPE ORDER BY TABLE_NAME, INDEX_NAME LIMIT 1000";
inline const std::string generatedQuery =
    "SELECT TABLE_NAME AS `Table`, COLUMN_NAME AS `Column`, COLUMN_TYPE AS `Type`, IF(EXTRA LIKE '%STORED%', 'Stored', 'Virtual') AS `Kind`, "
    "GENERATION_EXPRESSION AS `Expression` FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND COALESCE(GENERATION_EXPRESSION, '') <> '' "
    "ORDER BY TABLE_NAME, ORDINAL_POSITION LIMIT 2000";
inline const std::string mySqlJsonQuery =
    "SELECT TABLE_NAME AS `Table`, COLUMN_NAME AS `Column`, COLUMN_TYPE AS `Type`, IS_NULLABLE AS `Nullable`, 'Native JSON type' AS `Definition` "
    "FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND DATA_TYPE = 'json' ORDER BY TABLE_NAME, ORDINAL_POSITION LIMIT 2000";
// MariaDB's JSON is LONGTEXT with a json_valid check, so JSON columns are found by their check.
inline const std::string mariaDbJsonQuery =
    "SELECT c.TABLE_NAME AS `Table`, c.COLUMN_NAME AS `Column`, c.COLUMN_TYPE AS `Type`, c.IS_NULLABLE AS `Nullable`, CONCAT('CHECK (', k.CHECK_CLAUSE, ')') AS `Definition` "
    "FROM information_schema.CHECK_CONSTRAINTS k JOIN information_schema.COLUMNS c ON c.TABLE_SCHEMA = k.CONSTRAINT_SCHEMA AND c.TABLE_NAME = k.TABLE_NAME "
    "AND k.CHECK_CLAUSE = CONCAT('json_valid(`', REPLACE(c.COLUMN_NAME, '`', '``'), '`)') WHERE k.CONSTRAINT_SCHEMA = DATABASE() ORDER BY c.TABLE_NAME, c.ORDINAL_POSITION LIMIT 2000";
inline const std::string sequenceListQuery =
    "SELECT TABLE_NAME FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_TYPE = 'SEQUENCE' ORDER BY TABLE_NAME LIMIT 200";

// A routine's signature from its parameters: PROCEDURE p(IN a int, OUT b int) or FUNCTION f(a int) RETURNS int.
inline std::string signature(const std::string& name, const std::string& type, const std::string& returns, std::vector<Parameter> parameters) {
    std::ranges::sort(parameters, {}, &Parameter::position);
    std::string list;
    for (const auto& p : parameters)
        list += (list.empty() ? "" : ", ") + (type == "PROCEDURE" && !p.mode.empty() ? p.mode + " " : "") + ident(p.name) + " " + p.type;
    return type + " " + ident(name) + "(" + list + ")" + (type == "FUNCTION" && !returns.empty() ? " RETURNS " + returns : "");
}

// An event's schedule in CREATE EVENT's words: EVERY 1 DAY STARTS '…' or AT '…'.
inline std::string schedule(const std::string& type, const std::string& at, const std::string& value, const std::string& fieldName,
    const std::string& starts, const std::string& ends) {
    if (type == "ONE TIME") return "AT '" + at + "'";
    const bool digits = !value.empty() && std::ranges::all_of(value, [](char ch) { return g_ascii_isdigit(ch); });
    return "EVERY " + (digits ? value : "'" + value + "'") + " " + fieldName + (starts.empty() ? "" : " STARTS '" + starts + "'") + (ends.empty() ? "" : " ENDS '" + ends + "'");
}

inline InsightReport objectReport(const ObjectReading& reading) {
    struct Kind { const char* name; const std::optional<Result>* table; const std::string* note; };
    std::vector<Kind> kinds{{"Routines", &reading.routines, &reading.routineNote}, {"Triggers", &reading.triggers, &reading.triggerNote},
        {"Events", &reading.events, &reading.eventNote}};
    if (reading.mariaDb) kinds.push_back({"Sequences", &reading.sequences, &reading.sequenceNote});
    kinds.push_back({"Invisible indexes", &reading.invisible, &reading.invisibleNote});
    kinds.push_back({"Generated columns", &reading.generated, &reading.generatedNote});
    kinds.push_back({"JSON columns", &reading.json, &reading.jsonNote});
    auto count = [](const Kind& k) { return *k.table ? static_cast<long long>((*k.table)->rows.size()) : 0LL; };
    InsightReport result;
    result.facts.push_back({"Server", reading.version});
    for (const auto& k : kinds) result.facts.push_back({k.name, *k.table ? n(count(k)) : "Not readable"});
    if (!reading.scheduler.empty()) result.facts.push_back({"Event scheduler", reading.scheduler});
    long long most = 1;
    for (const auto& k : kinds) most = std::max(most, count(k));
    std::vector<Figures::BarRow> rows;
    for (size_t i = 0; i < kinds.size(); ++i)
        rows.push_back({kinds[i].name, {{static_cast<double>(count(kinds[i])) / static_cast<double>(most), Figures::series(static_cast<int>(i % 8)),
            std::string(kinds[i].name) + ": " + n(count(kinds[i]))}}, *kinds[i].table ? n(count(kinds[i])) : "not readable", kinds[i].name});
    result.figure = Figures::bars(rows, 860, 170, 120);
    result.caption = "The objects in this database besides tables and views, by kind. Click a bar to see them; each list shows its definition.";
    const std::map<std::string, std::string> notes{
        {"Routines", std::string("Stored procedures and functions with their parameters and bodies, from information_schema.ROUTINES and PARAMETERS. A body is empty unless this account defined the routine or has ") +
            (reading.mariaDb ? "SHOW CREATE ROUTINE (MariaDB 11.3+) or SELECT on mysql.proc." : "SHOW_ROUTINE (MySQL 8.0.20+) or global SELECT.")},
        {"Triggers", "Triggers on this database's tables, from information_schema.TRIGGERS. The TRIGGER privilege on a table is needed to see its triggers."},
        {"Events", std::string("Scheduled events with their schedule and status, from information_schema.EVENTS (the EVENT privilege is needed to list them).") +
            (reading.scheduler == "OFF" || reading.scheduler == "DISABLED" ? " The event scheduler is off, so no event runs until event_scheduler is ON." : "")},
        {"Sequences", "Sequences with their settings (SHOW CREATE SEQUENCE) and the next value not yet cached."},
        {"Invisible indexes", std::string("Indexes the optimizer ignores (") + (reading.mariaDb ? "IGNORED" : "INVISIBLE") +
            "). They are still maintained on every write; make one usable with ALTER TABLE … ALTER INDEX … " + (reading.mariaDb ? "NOT IGNORED" : "VISIBLE") + ", or drop it."},
        {"Generated columns", "Columns computed from an expression: virtual ones when read, stored ones when the row is written."},
        {"JSON columns", reading.mariaDb ? "MariaDB stores JSON as LONGTEXT with a json_valid check; these are the columns that have one." : "Columns of the native JSON type."}};
    for (const auto& k : kinds) {
        std::string lower = k.name;
        for (auto& ch : lower) ch = static_cast<char>(g_ascii_tolower(ch));
        const auto& note = notes.at(k.name);
        result.sections.push_back({k.name, !k.note->empty() ? *k.note : count(k) == 0 ? "This database has no " + lower + ". " + note : note,
            k.table->value_or(Figures::table({k.name}))});
    }
    return result;
}

// ---- Activity ----

struct Connection { long long id = 0; std::string user, host, database, command; long long seconds = 0; std::string state, statement, kind; };

struct ActivityReading {
    std::string version;
    // performance_schema.threads or information_schema.PROCESSLIST.
    std::string source, note;
    std::vector<Connection> connections;
    bool hideSleeping = true;
    long long self = 0;
};

inline const std::string threadQuery =
    "SELECT PROCESSLIST_ID, COALESCE(PROCESSLIST_USER, ''), COALESCE(PROCESSLIST_HOST, ''), COALESCE(PROCESSLIST_DB, ''), COALESCE(PROCESSLIST_COMMAND, ''), "
    "COALESCE(PROCESSLIST_TIME, 0), COALESCE(PROCESSLIST_STATE, ''), COALESCE(LEFT(PROCESSLIST_INFO, 2000), ''), COALESCE(CONNECTION_TYPE, '') "
    "FROM performance_schema.threads WHERE TYPE = 'FOREGROUND' AND PROCESSLIST_ID IS NOT NULL ORDER BY PROCESSLIST_TIME DESC, PROCESSLIST_ID LIMIT 1000";
inline const std::string processListQuery =
    "SELECT ID, COALESCE(USER, ''), COALESCE(HOST, ''), COALESCE(DB, ''), COALESCE(COMMAND, ''), COALESCE(TIME, 0), COALESCE(STATE, ''), "
    "COALESCE(LEFT(INFO, 2000), ''), '' FROM information_schema.PROCESSLIST ORDER BY TIME DESC, ID LIMIT 1000";

inline bool sleeping(const Connection& c) { return c.command == "Sleep"; }
// Server threads that show in the list but run no client's statements.
inline bool background(const Connection& c) {
    const bool daemon = c.command == "Daemon" || c.command == "Binlog Dump" || c.command == "Binlog Dump GTID" || c.command == "Connect";
    return (daemon && c.statement.empty()) || c.user == "event_scheduler" || c.user == "system user";
}

// The Server view's activity: connections running a statement (not sleeping, not server threads), longest first.
inline Result runningTable(const std::vector<Connection>& connections) {
    std::vector<const Connection*> running;
    for (const auto& c : connections) if (!sleeping(c) && !background(c)) running.push_back(&c);
    std::ranges::stable_sort(running, [](const Connection* a, const Connection* b) { return a->seconds != b->seconds ? a->seconds > b->seconds : a->id < b->id; });
    auto table = Figures::table({"Connection", "User", "Host", "Database", "Command", "Seconds", "State", "Statement"});
    for (size_t i = 0; i < running.size() && i < 100; ++i) {
        const auto* c = running[i];
        Figures::addRow(table, {std::to_string(c->id), c->user, c->host, c->database, c->command, std::to_string(c->seconds), c->state, c->statement.substr(0, 300)});
    }
    return table;
}

inline InsightReport activityReport(const ActivityReading& reading) {
    std::vector<const Connection*> shown, running, top;
    for (const auto& c : reading.connections) {
        if (!(reading.hideSleeping && sleeping(c))) shown.push_back(&c);
        if (!sleeping(c) && !background(c)) running.push_back(&c);
    }
    const Connection* longest = nullptr;
    for (const auto* c : running) if (c->id != reading.self && (!longest || c->seconds > longest->seconds)) longest = c;
    const auto sleepers = std::ranges::count_if(reading.connections, sleeping);
    const auto threads = std::ranges::count_if(reading.connections, [](const Connection& c) { return background(c) && !sleeping(c); });
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"Connections", n(static_cast<long long>(reading.connections.size()))},
        {"Running a statement", n(static_cast<long long>(running.size()))},
        {"Sleeping", n(sleepers)},
        {"Server threads", n(threads)},
        {"Longest running", longest ? ServerFacts::uptime(static_cast<double>(longest->seconds)) + " · connection " + std::to_string(longest->id) + " (" + longest->user + ")"
            : std::string("Nothing but this view")},
        {"Read from", reading.source}});
    // Server threads (the event scheduler and the like) run for as long as the server has; they'd hide everything else.
    for (const auto* c : shown) if (c->id != reading.self && !background(*c)) top.push_back(c);
    std::ranges::stable_sort(top, [](const Connection* a, const Connection* b) { return a->seconds > b->seconds; });
    if (top.size() > 12) top.resize(12);
    long long most = 1;
    for (const auto* c : top) most = std::max(most, c->seconds);
    std::vector<Figures::BarRow> bars;
    for (const auto* c : top) {
        const auto time = ServerFacts::uptime(static_cast<double>(c->seconds));
        bars.push_back({std::to_string(c->id) + " · " + c->user, {{static_cast<double>(std::max(0LL, c->seconds)) / static_cast<double>(most),
            sleeping(*c) ? "muted" : c->seconds >= 60 ? "accent" : Figures::series(0),
            c->command + " for " + time + (c->state.empty() ? "" : " · " + c->state) + (c->statement.empty() ? "" : " · " + shortText(c->statement, 160))}},
            time + " · " + (c->state.empty() ? c->command : c->state), std::to_string(c->id)});
    }
    auto table = Figures::table({"Connection", "User", "Host", "Database", "Command", "Time", "State", "Statement", "Connection type"});
    for (const auto* c : shown)
        Figures::addRow(table, {std::to_string(c->id), c->user, c->host, c->database, c->command, ServerFacts::uptime(static_cast<double>(c->seconds)), c->state, c->statement, c->kind});
    struct Group { long long count = 0, running = 0, sleeping = 0, longest = 0; };
    std::map<std::string, Group> groups;
    for (const auto& c : reading.connections) {
        auto& g = groups[c.user.empty() ? "(server)" : c.user];
        ++g.count;
        if (!sleeping(c) && !background(c)) ++g.running;
        if (sleeping(c)) ++g.sleeping;
        g.longest = std::max(g.longest, c.seconds);
    }
    std::vector<std::pair<std::string, Group>> ordered(groups.begin(), groups.end());
    std::ranges::stable_sort(ordered, [](const auto& a, const auto& b) { return a.second.count > b.second.count; });
    auto users = Figures::table({"User", "Connections", "Running", "Sleeping", "Longest"});
    for (const auto& [user, g] : ordered)
        Figures::addRow(users, {user, n(g.count), n(g.running), n(g.sleeping), ServerFacts::uptime(static_cast<double>(g.longest))});
    result.caption = top.empty() ? (reading.hideSleeping ? "Nothing else is running; sleeping connections are hidden." : "No other connection is open.")
        : "The connections in their current command longest, besides this one and the server's own threads. Green is running a statement, copper has run for a minute or more and grey is sleeping (idle).";
    if (!top.empty()) result.figure = Figures::bars(bars, 860, 170, 220);
    std::string note = reading.note;
    if (reading.hideSleeping) note += (note.empty() ? "" : " ") + std::string("Sleeping (idle) connections are hidden.");
    result.sections.push_back({"Connections", note, std::move(table)});
    result.sections.push_back({"By user", "Connections grouped by account.", std::move(users)});
    return result;
}
}  // namespace MySqlExtras
