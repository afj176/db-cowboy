#pragma once

#include "figures.hpp"

#include <optional>

// Health from the server's own instrumentation (README, MySQL and MariaDB health): the statements that took the most
// time from performance_schema's statement digests, statements that scan whole tables, indexes no query has used since
// the server started, indexes another index already covers, table I/O, lock waits, and the latest deadlock from SHOW
// ENGINE INNODB STATUS. Like Statement digests, the lists cover the connected database only; the counters are the
// server's. Each part says what it needs when the server or account can't provide it.
namespace MySqlHealth {
inline constexpr const char* digestQuery = R"SQL(
    SELECT COALESCE(SCHEMA_NAME, ''), DIGEST_TEXT, COUNT_STAR, SUM_TIMER_WAIT, AVG_TIMER_WAIT, SUM_ROWS_EXAMINED, SUM_ROWS_SENT,
           SUM_NO_INDEX_USED, SUM_NO_GOOD_INDEX_USED, SUM_CREATED_TMP_DISK_TABLES
    FROM performance_schema.events_statements_summary_by_digest
    WHERE DIGEST_TEXT IS NOT NULL AND CAST(SCHEMA_NAME AS BINARY) = CAST(DATABASE() AS BINARY)
    ORDER BY SUM_TIMER_WAIT DESC, DIGEST LIMIT 50
)SQL";

inline constexpr const char* unusedIndexQuery = R"SQL(
    SELECT OBJECT_SCHEMA AS `Schema`, OBJECT_NAME AS `Table`, INDEX_NAME AS `Index` FROM performance_schema.table_io_waits_summary_by_index_usage
    WHERE INDEX_NAME IS NOT NULL AND INDEX_NAME <> 'PRIMARY' AND COUNT_STAR = 0
      AND CAST(OBJECT_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY)
    ORDER BY OBJECT_NAME, INDEX_NAME LIMIT 200
)SQL";

inline constexpr const char* tableIoQuery = R"SQL(
    SELECT OBJECT_SCHEMA, OBJECT_NAME, COUNT_READ, COUNT_WRITE, SUM_TIMER_WAIT FROM performance_schema.table_io_waits_summary_by_table
    WHERE CAST(OBJECT_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY) AND COUNT_STAR > 0
    ORDER BY SUM_TIMER_WAIT DESC LIMIT 25
)SQL";

inline constexpr const char* indexColumnsQuery = R"SQL(
    SELECT TABLE_SCHEMA, TABLE_NAME, INDEX_NAME, NON_UNIQUE, SEQ_IN_INDEX, COALESCE(COLUMN_NAME, ''), COALESCE(SUB_PART, 0), INDEX_TYPE
    FROM information_schema.STATISTICS
    WHERE CAST(TABLE_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY)
    ORDER BY TABLE_NAME, INDEX_NAME, SEQ_IN_INDEX LIMIT 20000
)SQL";

// MySQL 8 keeps lock waits in performance_schema; MariaDB in information_schema.
inline constexpr const char* mySqlLockWaitQuery = R"SQL(
    SELECT w.REQUESTING_ENGINE_TRANSACTION_ID AS `Waiting`, w.BLOCKING_ENGINE_TRANSACTION_ID AS `Blocking`, l.OBJECT_SCHEMA AS `Schema`,
           l.OBJECT_NAME AS `Table`, l.INDEX_NAME AS `Index`, l.LOCK_MODE AS `Mode`
    FROM performance_schema.data_lock_waits w JOIN performance_schema.data_locks l ON l.ENGINE_LOCK_ID = w.REQUESTING_ENGINE_LOCK_ID
    WHERE CAST(l.OBJECT_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY) LIMIT 50
)SQL";

inline constexpr const char* mariaDbLockWaitQuery = R"SQL(
    SELECT w.requesting_trx_id AS `Waiting`, w.blocking_trx_id AS `Blocking`, DATABASE() AS `Schema`, l.lock_table AS `Table`,
           l.lock_index AS `Index`, l.lock_mode AS `Mode`
    FROM information_schema.INNODB_LOCK_WAITS w JOIN information_schema.INNODB_LOCKS l ON l.lock_id = w.requested_lock_id
    WHERE l.lock_table LIKE CONCAT('`', REPLACE(DATABASE(), '`', '``'), '`.%') LIMIT 50
)SQL";

struct Digest {
    std::string schema, text;
    long long count = 0;
    double total = 0, average = 0;
    long long examined = 0, sent = 0, noIndex = 0, noGoodIndex = 0, tmpDisk = 0;
};
struct IndexColumn { std::string schema, table, index; bool unique = false; int position = 0; std::string column; long long subPart = 0; std::string type; };
struct RedundantIndex { std::string schema, table, redundant, covering; };

// What was read; each part is empty when it couldn't be, with the reason in its note.
struct Reading {
    bool performanceSchema = false;
    std::map<std::string, std::string> status;
    std::optional<std::vector<Digest>> digests;
    std::string digestNote;
    std::optional<Result> unused;
    std::string unusedNote;
    std::optional<std::vector<IndexColumn>> indexes;
    std::string indexNote;
    std::optional<Result> tableIo;
    std::string tableIoNote;
    std::optional<Result> lockWaits;
    std::string lockNote;
    std::optional<std::string> innodbStatus;
    std::string innodbNote;
};

// "2.4 s", "18 ms" or "640 µs" from picoseconds, the unit performance_schema timers use.
inline std::string picos(double value) { return std::isfinite(value) ? Figures::micros(value / 1'000'000) : ""; }

inline std::string shortText(const std::string& text, size_t length = 90) {
    std::string single;
    bool space = false;
    for (const char ch : text) {
        if (ch == '\n' || ch == '\r' || ch == '\t' || ch == ' ') { space = !single.empty(); continue; }
        if (space) { single += ' '; space = false; }
        single += ch;
    }
    if (g_utf8_strlen(single.c_str(), -1) <= static_cast<glong>(length)) return single;
    return single.substr(0, g_utf8_offset_to_pointer(single.c_str(), static_cast<glong>(length)) - single.c_str()) + "…";
}

inline std::string grouped(long long value) {
    auto text = std::to_string(value < 0 ? -value : value);
    for (int i = static_cast<int>(text.size()) - 3; i > 0; i -= 3) text.insert(static_cast<size_t>(i), ",");
    return (value < 0 ? "-" : "") + text;
}

// Indexes another index on the same table already covers: its columns are a leading prefix of the other's (or the
// same columns), and it doesn't enforce uniqueness the other lacks. Full-text and spatial indexes are left out.
inline std::vector<RedundantIndex> redundant(const std::vector<IndexColumn>& columns) {
    struct Index { std::string name; bool unique; std::vector<std::string> columns; };
    std::map<std::pair<std::string, std::string>, std::map<std::string, Index>> tables;
    for (const auto& column : columns) {
        if (column.type != "BTREE" && column.type != "HASH") continue;
        auto& index = tables[{column.schema, column.table}][column.index];
        index.name = column.index;
        index.unique = column.unique;
        if (index.columns.size() < static_cast<size_t>(column.position)) index.columns.resize(static_cast<size_t>(column.position));
        index.columns[static_cast<size_t>(column.position - 1)] = column.column + (column.subPart > 0 ? "(" + std::to_string(column.subPart) + ")" : "");
    }
    std::vector<RedundantIndex> result;
    for (const auto& [key, indexes] : tables) {
        for (const auto& [name, index] : indexes) {
            if (name == "PRIMARY" || std::ranges::any_of(index.columns, [](const auto& column) { return column.empty(); })) continue;
            const Index* best = nullptr;
            auto rank = [](const Index& other) { return std::tuple(-static_cast<long>(other.columns.size()), other.name == "PRIMARY" ? 0 : 1, other.name); };
            for (const auto& [otherName, other] : indexes) {
                if (otherName == name || other.columns.size() < index.columns.size() ||
                    !std::equal(index.columns.begin(), index.columns.end(), other.columns.begin())) continue;
                if (index.unique && !(other.unique && other.columns.size() == index.columns.size())) continue;
                // Of two identical indexes, only the later name is reported, so one of them stays.
                if (!(other.columns.size() > index.columns.size() || otherName == "PRIMARY" || (other.unique && !index.unique) ||
                      (other.unique == index.unique && otherName < name))) continue;
                if (!best || rank(other) < rank(*best)) best = &other;
            }
            if (!best) continue;
            std::string list;
            for (const auto& column : best->columns) list += (list.empty() ? "" : ", ") + column;
            result.push_back({key.first, key.second, name, best->name + " (" + list + ")"});
        }
    }
    return result;
}

// The LATEST DETECTED DEADLOCK section of SHOW ENGINE INNODB STATUS, or empty when there has been none.
inline std::string latestDeadlock(const std::string& status) {
    const auto start = status.find("LATEST DETECTED DEADLOCK");
    if (start == std::string::npos) return "";
    const auto line = status.find('\n', start);
    const auto body = line == std::string::npos ? std::string::npos : status.find('\n', line + 1);
    if (body == std::string::npos) return "";
    const auto end = status.find("\n------------\nTRANSACTIONS", body);
    auto text = status.substr(body + 1, end == std::string::npos ? std::string::npos : end - body - 1);
    while (!text.empty() && g_ascii_isspace(text.back())) text.pop_back();
    while (!text.empty() && g_ascii_isspace(text.front())) text.erase(text.begin());
    return text;
}

inline InsightReport report(const Reading& reading) {
    auto get = [&](const char* name) {
        std::string key = name;
        for (auto& c : key) c = static_cast<char>(g_ascii_tolower(c));
        return reading.status.contains(key) ? reading.status.at(key) : std::string{};
    };
    const auto requests = ServerFacts::number(get("Innodb_buffer_pool_read_requests")), reads = ServerFacts::number(get("Innodb_buffer_pool_reads"));
    const auto tmp = ServerFacts::number(get("Created_tmp_tables")), tmpDisk = ServerFacts::number(get("Created_tmp_disk_tables"));
    const std::optional<std::string> deadlock = reading.innodbStatus ? std::optional(latestDeadlock(*reading.innodbStatus)) : std::nullopt;
    const auto covered = reading.indexes ? std::optional(redundant(*reading.indexes)) : std::nullopt;
    std::string firstLine = deadlock ? deadlock->substr(0, deadlock->find('\n')) : "";
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"performance_schema", reading.performanceSchema ? "On" : "Off"},
        {"Statement digests", reading.digests ? std::to_string(reading.digests->size()) + (reading.digests->size() == 50 ? "+" : "") : ""},
        {"Buffer pool hit rate", requests && reads ? ServerFacts::hitRate(*requests - *reads, *reads) : ""},
        {"Full table scans", get("Select_scan")},
        {"Joins without an index", get("Select_full_join")},
        {"Temporary tables on disk", tmp && tmpDisk && *tmp > 0
            ? grouped(static_cast<long long>(*tmpDisk)) + " of " + grouped(static_cast<long long>(*tmp)) + " (" + Figures::percent(*tmpDisk / *tmp) + ")" : ""},
        {"Slow queries", get("Slow_queries")},
        {"Unused indexes", reading.unused ? std::to_string(reading.unused->rows.size()) : ""},
        {"Redundant indexes", covered ? std::to_string(covered->size()) : ""},
        {"Latest deadlock", !deadlock ? "" : deadlock->empty() ? "None since the server started" : shortText(firstLine, 60)}});
    if (reading.digests && !reading.digests->empty()) {
        const auto& top = *reading.digests;
        double total = 0;
        for (const auto& digest : top) total += digest.total;
        std::vector<Figures::BarRow> rows;
        for (size_t i = 0; i < top.size() && i < 10; ++i) {
            const auto& d = top[i];
            rows.push_back({shortText(d.text, 34), {{top[0].total > 0 ? d.total / top[0].total : 0, d.noIndex > 0 ? "accent" : Figures::series(0),
                shortText(d.text, 200) + " · " + grouped(d.count) + " runs · " + picos(d.total) + " in all"}},
                picos(d.total) + " · " + Figures::percent(total > 0 ? d.total / total : 0), std::to_string(i), ""});
        }
        result.figure = Figures::bars(rows, 860, 260, 130);
        result.caption = "The statements that took the most time since the server started, longest first. Copper bars ran without an index. Click one to copy it into the editor.";
    } else result.caption = reading.digests ? "No statements have been recorded yet." : reading.digestNote;
    auto statements = Figures::table({"Statement", "Schema", "Runs", "Total time", "Average", "Rows examined", "Rows sent", "Without index", "Disk temp tables"});
    auto scans = Figures::table({"Statement", "Schema", "Runs", "Without index", "Without a good index", "Rows examined"});
    for (const auto& d : reading.digests.value_or(std::vector<Digest>{})) {
        Figures::addRow(statements, {shortText(d.text, 400), d.schema, grouped(d.count), picos(d.total), picos(d.average), grouped(d.examined),
            grouped(d.sent), grouped(d.noIndex), grouped(d.tmpDisk)});
        if (d.noIndex > 0 || d.noGoodIndex > 0)
            Figures::addRow(scans, {shortText(d.text, 400), d.schema, grouped(d.count), grouped(d.noIndex), grouped(d.noGoodIndex), grouped(d.examined)});
    }
    auto redundantTable = Figures::table({"Schema", "Table", "Index", "Covered by"});
    for (const auto& item : covered.value_or(std::vector<RedundantIndex>{})) Figures::addRow(redundantTable, {item.schema, item.table, item.redundant, item.covering});
    auto deadlockTable = Figures::table({"Latest deadlock"});
    if (deadlock) {
        size_t start = 0, count = 0;
        while (start < deadlock->size() && count < 400) {
            auto end = deadlock->find('\n', start);
            if (end == std::string::npos) end = deadlock->size();
            auto line = deadlock->substr(start, end - start);
            while (!line.empty() && g_ascii_isspace(line.back())) line.pop_back();
            if (!line.empty()) { Figures::addRow(deadlockTable, {line}); ++count; }
            start = end + 1;
        }
    }
    auto note = [](const std::string& reason, const char* fallback) { return reason.empty() ? std::string(fallback) : reason; };
    result.sections.push_back({"Top statements", note(reading.digestNote, "This database's statement digests since the server started (or since they were last reset), by total time."), std::move(statements)});
    result.sections.push_back({"Full scans", note(reading.digestNote, "Statements that read rows without using an index. An index on their filter columns usually fixes this."), std::move(scans)});
    result.sections.push_back({"Unused indexes", note(reading.unusedNote, "Indexes no query has used since the server started. Check after the server has run a normal workload; a recent restart makes every index look unused."),
        reading.unused.value_or(Figures::table({"Schema", "Table", "Index"}))});
    result.sections.push_back({"Redundant indexes", note(reading.indexNote, "Indexes whose columns lead another index on the same table, so the other index can serve their queries."), std::move(redundantTable)});
    result.sections.push_back({"Table I/O", note(reading.tableIoNote, "Tables by the time spent reading and writing their rows."),
        reading.tableIo.value_or(Figures::table({"Schema", "Table", "Reads", "Writes", "Time"}))});
    result.sections.push_back({"Lock waits", note(reading.lockNote, "Transactions waiting for a lock another transaction holds, right now."),
        reading.lockWaits.value_or(Figures::table({"Waiting", "Blocking", "Schema", "Table", "Index", "Mode"}))});
    result.sections.push_back({"Latest deadlock", note(reading.innodbNote, deadlock && deadlock->empty() ? "InnoDB has not detected a deadlock since the server started." : "From SHOW ENGINE INNODB STATUS."),
        std::move(deadlockTable)});
    return result;
}
}  // namespace MySqlHealth
