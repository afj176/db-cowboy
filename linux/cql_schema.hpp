#pragma once

#include "cql_cluster.hpp"

// A table's options and the keyspace's other schema objects (README, Cassandra schema): compaction, compression,
// caching, TTL, tombstone and retry settings from system_schema.tables (and system_schema.scylla_tables on ScyllaDB),
// each with a plain explanation; user-defined types, materialized views, functions and aggregates; and the server's own
// DESCRIBE output where it has one (Cassandra 4.0+, ScyllaDB).
namespace CqlSchema {
// What each table option does, in a line.
inline const std::map<std::string, std::string>& explanations() {
    static const std::map<std::string, std::string> lines{
        {"compaction", "How SSTables are merged: SizeTiered suits heavy writes, Leveled suits reads, TimeWindow suits time series with TTLs, Unified (Cassandra 5.0) adapts between them."},
        {"compression", "How SSTable data is compressed on disk and in what chunk size; smaller chunks read less to fetch one row, larger ones compress better."},
        {"caching", "What this table keeps in the key cache (ALL or NONE) and how many rows per partition go in the row cache."},
        {"bloom_filter_fp_chance", "Chance that an SSTable's bloom filter wrongly says it may hold a partition. Lower costs memory but saves disk reads."},
        {"gc_grace_seconds", "How long tombstones are kept before compaction may drop them. Repair must reach every replica within this time, or deleted data can come back."},
        {"default_time_to_live", "Seconds until newly written cells expire when a write sets no TTL; 0 means they don't expire."},
        {"speculative_retry", "When a read asks one more replica because the first is slow: at a latency percentile (99p), after a fixed time, ALWAYS or NONE."},
        {"additional_write_policy", "When a write is also sent to another replica because one is slow (Cassandra 4.0+), like speculative_retry for writes."},
        {"memtable_flush_period_in_ms", "Flush the memtable to an SSTable at least this often; 0 flushes only when memory or the commit log need it."},
        {"memtable", "Which memtable configuration from cassandra.yaml this table uses (Cassandra 5.0)."},
        {"read_repair", "BLOCKING repairs replicas that disagree before answering a read at QUORUM or above; NONE leaves it to repair (Cassandra 4.0+)."},
        {"read_repair_chance", "Old chance-based read repair across data centers; removed in Cassandra 4.0."},
        {"dclocal_read_repair_chance", "Old chance-based read repair within the data center; removed in Cassandra 4.0."},
        {"crc_check_chance", "Chance that a read verifies the checksum of the compressed chunk it reads."},
        {"min_index_interval", "The densest the partition index summary gets: one entry per this many partitions."},
        {"max_index_interval", "The sparsest the partition index summary may get when memory is short."},
        {"comment", "A free-text description of the table."},
        {"cdc", "Whether change data capture keeps a log of changes to this table."},
        {"extensions", "Server extensions to the table's schema; ScyllaDB keeps tombstone_gc here."},
        {"flags", "How the table is stored: compound (has clustering columns or several columns), counter, dense, super."},
        {"id", "The table's ID, which also names its data directory."},
        {"incremental_backups", "Whether each flushed SSTable is also hard-linked into the backups directory (Cassandra 5.0)."},
        {"allow_auto_snapshot", "Whether a snapshot is taken automatically before the table is dropped or truncated (Cassandra 5.0)."},
        {"partitioner", "A per-table partitioner, when it differs from the cluster's (ScyllaDB)."},
        {"version", "The version of this table's schema (ScyllaDB)."},
        {"committed_by_group0", "Whether the schema change went through ScyllaDB's Raft group 0 (ScyllaDB)."},
        {"tombstone_gc", "When ScyllaDB may drop tombstones: after gc_grace_seconds (timeout), after repair, immediately, or never (ScyllaDB)."}};
    return lines;
}

struct Option { std::string name, value, source; };
struct Options {
    std::string engine, keyspace, table;
    std::vector<Option> values;
    std::string replication, durableWrites, tablets;
};

// The entries of a map as the workspace prints it: {class: …, max_threshold: 32}.
inline std::vector<std::pair<std::string, std::string>> entries(const std::string& map) {
    auto inner = map;
    if (inner.starts_with("{")) inner.erase(0, 1);
    if (inner.ends_with("}")) inner.pop_back();
    std::vector<std::pair<std::string, std::string>> result;
    size_t start = 0;
    while (start < inner.size()) {
        auto end = inner.find(", ", start);
        if (end == std::string::npos) end = inner.size();
        const auto part = inner.substr(start, end - start);
        const auto colon = part.find(": ");
        if (colon != std::string::npos && colon > 0) result.emplace_back(part.substr(0, colon), part.substr(colon + 2));
        start = end + 2;
    }
    return result;
}

inline std::string entry(const std::string& map, const std::string& key) {
    for (const auto& [name, value] : entries(map)) if (name == key) return value;
    return "";
}

// A Java class name without its package: TimeWindowCompactionStrategy.
inline std::string shortClass(const std::string& name) {
    const auto dot = name.rfind('.');
    return dot == std::string::npos ? name : name.substr(dot + 1);
}

inline InsightReport optionsReport(const Options& options) {
    const auto value = [&](const std::string& name) {
        for (const auto& o : options.values) if (o.name == name) return o.value;
        return std::string();
    };
    const auto compression = value("compression");
    auto compressor = shortClass(entry(compression, "class"));
    if (compressor.empty()) compressor = shortClass(entry(compression, "sstable_compression"));
    const auto chunk = entry(compression, "chunk_length_in_kb");
    const auto ttl = ServerFacts::number(value("default_time_to_live")).value_or(0);
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"Table", options.keyspace + "." + options.table}, {"Compaction", shortClass(entry(value("compaction"), "class"))},
        {"Compression", compression.empty() ? "" : compressor.empty() ? "Off" : compressor + (chunk.empty() ? "" : ", " + chunk + " KB chunks")},
        {"Caching", value("caching").empty() ? "" : "keys " + entry(value("caching"), "keys") + ", rows per partition " + entry(value("caching"), "rows_per_partition")},
        {"Default TTL", ttl > 0 ? ServerFacts::uptime(ttl) : value("default_time_to_live").empty() ? "" : "None"},
        {"Tombstones kept for", ServerFacts::uptime(ServerFacts::number(value("gc_grace_seconds")))},
        {"Speculative retry", value("speculative_retry")}, {"Replication", options.replication},
        {"Durable writes", options.durableWrites}, {"Tablets", options.tablets}});
    static const std::vector<std::string> order{"compaction", "compression", "caching", "bloom_filter_fp_chance", "gc_grace_seconds", "default_time_to_live",
        "speculative_retry", "additional_write_policy", "memtable_flush_period_in_ms", "memtable", "read_repair", "crc_check_chance",
        "min_index_interval", "max_index_interval", "comment", "cdc"};
    auto sorted = options.values;
    const auto rank = [&](const Option& o) { const auto at = std::ranges::find(order, o.name); return at == order.end() ? 1000 : static_cast<int>(at - order.begin()); };
    std::ranges::stable_sort(sorted, [&](const Option& a, const Option& b) {
        return std::make_tuple(rank(a), a.source, a.name) < std::make_tuple(rank(b), b.source, b.name);
    });
    auto table = Figures::table({"Option", "Value", "What it does"});
    for (const auto& o : sorted) {
        if (o.name == "keyspace_name" || o.name == "table_name") continue;
        Figures::addRow(table, {o.source.empty() ? o.name : o.name + " (" + o.source + ")", o.value,
            explanations().contains(o.name) ? explanations().at(o.name) : ""});
    }
    auto parts = Figures::table({"Setting", "Value"});
    for (const auto* name : {"compaction", "compression", "caching"})
        for (const auto& [key, setting] : entries(value(name))) Figures::addRow(parts, {std::string(name) + "." + key, setting});
    result.caption = options.engine == "ScyllaDB"
        ? "Options from system_schema.tables, with ScyllaDB's own from system_schema.scylla_tables. Change them with ALTER TABLE … WITH; DB Cowboy only reads them."
        : "Options from system_schema.tables. Change them with ALTER TABLE … WITH; DB Cowboy only reads them.";
    result.sections.push_back({"Options", "Every option the server stores for this table, the important ones first.", std::move(table)});
    result.sections.push_back({"Compaction and compression", "The sub-options of the compaction, compression and caching maps.", std::move(parts)});
    return result;
}

// ---- Types, views and functions ----

struct UserType { std::string name, fields; bool operator==(const UserType&) const = default; };
struct View { std::string name, base, where; bool allColumns = false; };
struct Function { std::string name, arguments, returns, language; bool calledOnNull = false; std::string body; };
struct Aggregate { std::string name, arguments, stateFunction, stateType, finalFunction, initialState, returns; };
struct Statement { std::string kind, name, text; };
struct Objects {
    std::string engine, keyspace;
    std::vector<UserType> types;
    std::vector<View> views;
    std::vector<Function> functions;
    std::vector<Aggregate> aggregates;
    std::vector<Statement> describe;
    std::string describeNote;
};

inline const std::string scyllaFunctions = "ScyllaDB 6 keeps user-defined functions and aggregates behind the experimental udf feature (Lua or WebAssembly) and enable_user_defined_functions.";
inline const std::string cassandraFunctions = "Cassandra creates user-defined functions only when user_defined_functions_enabled is true in cassandra.yaml.";
inline const std::string noDescribe = "This server has no server-side DESCRIBE; it needs Cassandra 4.0 or later, or ScyllaDB 5.4 or later.";

// The items of a list as the workspace prints it, [a, map<text, int>], split only at top-level commas.
inline std::vector<std::string> items(const std::string& list) {
    auto inner = list;
    if (inner.starts_with("[")) inner.erase(0, 1);
    if (inner.ends_with("]")) inner.pop_back();
    std::vector<std::string> result;
    std::string current;
    int depth = 0;
    for (size_t i = 0; i < inner.size(); ++i) {
        const char c = inner[i];
        if (c == '<' || c == '(') ++depth;
        if (c == '>' || c == ')') --depth;
        if (depth == 0 && c == ',' && i + 1 < inner.size() && inner[i + 1] == ' ') { result.push_back(current); current.clear(); ++i; continue; }
        current += c;
    }
    if (!current.empty()) result.push_back(current);
    return result;
}

// "street text, city text" from parallel lists of names and types.
inline std::string pairs(const std::vector<std::string>& names, const std::vector<std::string>& types) {
    std::vector<std::string> parts;
    for (size_t i = 0; i < std::max(names.size(), types.size()); ++i)
        parts.push_back(i < names.size() && i < types.size() ? names[i] + " " + types[i] : i < names.size() ? names[i] : types[i]);
    return CqlCluster::joined(parts);
}

inline InsightReport objectsReport(const Objects& objects) {
    const auto count = [](size_t n) { return CqlTrace::grouped(static_cast<long long>(n)); };
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"Keyspace", objects.keyspace}, {"User-defined types", count(objects.types.size())}, {"Materialized views", count(objects.views.size())},
        {"Functions", count(objects.functions.size())}, {"Aggregates", count(objects.aggregates.size())},
        {"DESCRIBE", objects.describe.empty() ? "" : count(objects.describe.size()) + " statements"}});
    auto types = Figures::table({"Type", "Fields"});
    for (const auto& t : objects.types) Figures::addRow(types, {t.name, t.fields});
    auto views = Figures::table({"View", "Base table", "Where", "Columns"});
    for (const auto& v : objects.views) Figures::addRow(views, {v.name, v.base, v.where, v.allColumns ? "All" : "Selected"});
    auto functions = Figures::table({"Function", "Returns", "Language", "On null input", "Body"});
    for (const auto& f : objects.functions) Figures::addRow(functions, {f.name + "(" + f.arguments + ")", f.returns, f.language, f.calledOnNull ? "Called" : "Returns null", f.body});
    auto aggregates = Figures::table({"Aggregate", "State function", "State type", "Final function", "Initial state", "Returns"});
    for (const auto& a : objects.aggregates)
        Figures::addRow(aggregates, {a.name + "(" + a.arguments + ")", a.stateFunction, a.stateType, a.finalFunction, a.initialState, a.returns});
    auto describe = Figures::table({"Kind", "Name", "Statement"});
    for (const auto& s : objects.describe) Figures::addRow(describe, {s.kind, s.name, s.text});
    const auto& functionNote = objects.engine == "ScyllaDB" ? scyllaFunctions : cassandraFunctions;
    result.caption = objects.keyspace + ": " + count(objects.types.size()) + " types, " + count(objects.views.size()) + " materialized views, " +
        count(objects.functions.size()) + " functions and " + count(objects.aggregates.size()) + " aggregates, from system_schema." +
        (objects.views.empty() ? "" : " A materialized view is kept up to date by the server from its base table; reads from it need no ALLOW FILTERING.");
    result.sections.push_back({"Types", objects.types.empty() ? "This keyspace has no user-defined types." :
        "From system_schema.types. Columns of these types need frozen<…> to be used in keys or collections.", std::move(types)});
    result.sections.push_back({"Views", objects.views.empty() ? "This keyspace has no materialized views. Cassandra creates them only when materialized_views_enabled is true." :
        "From system_schema.views: each view's base table and the rows it selects.", std::move(views)});
    result.sections.push_back({"Functions", objects.functions.empty() ? "This keyspace has no user-defined functions. " + functionNote : "From system_schema.functions.", std::move(functions)});
    result.sections.push_back({"Aggregates", objects.aggregates.empty() ? "This keyspace has no user-defined aggregates. " + functionNote :
        "From system_schema.aggregates: the state function runs once per row, the final function once at the end.", std::move(aggregates)});
    result.sections.push_back({"DESCRIBE", !objects.describeNote.empty() ? objects.describeNote :
        "The server's own DESCRIBE KEYSPACE output: the CQL that recreates each object.", std::move(describe)});
    return result;
}
}  // namespace CqlSchema
