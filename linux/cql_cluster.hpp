#pragma once

#include "cql_trace.hpp"
#include "figures.hpp"

#include <map>
#include <set>

// The cluster card (README, Cassandra cluster): every node from system.local and system.peers_v2 (or system.peers)
// with its data center, rack, release, token count, host ID and schema version, a warning when nodes disagree about
// the schema, and on ScyllaDB 6.0+ how each table's tablets are spread over the nodes (system.tablets). Hot spots
// (ScyllaDB's large partition, row and cell records) and node health (Cassandra 4.0+ virtual tables, ScyllaDB's
// runtime_info) read the servers' own instrumentation tables.
namespace CqlCluster {
struct Node { std::string address, dataCenter, rack, version; int tokens = 0; std::string hostId, schemaVersion; bool local = false; };
// One table's tablets and how many tablet replicas each node (by host ID) holds.
struct TabletTable { std::string keyspace, table; int tablets = 0; std::map<std::string, int> replicas; };
struct Reading {
    std::string engine, keyspace;
    std::vector<Node> nodes;
    std::vector<TabletTable> tablets;
    // Why there are no tablets to show: Cassandra, no grant, or no keyspace uses them.
    std::string tabletNote;
};

inline const std::string cassandraTablets = "Tablets are a ScyllaDB 6.0+ feature. Cassandra places data by token ranges: each node owns the ranges after its tokens.";
inline const std::string noTablets = "No keyspace on this cluster uses tablets. ScyllaDB 6.0+ gives tablets to new NetworkTopologyStrategy keyspaces when enable_tablets is on.";

inline std::string shortId(const std::string& id) { return id.size() > 8 ? id.substr(0, 8) : id; }

inline std::string joined(const std::vector<std::string>& parts, const std::string& separator = ", ") {
    std::string text;
    for (size_t i = 0; i < parts.size(); ++i) text += (i ? separator : "") + parts[i];
    return text;
}

// The note for a table this account couldn't read, naming the grant.
inline std::string denied(const std::string& table) {
    return "This account may not read " + table + ". A superuser can allow it with GRANT SELECT ON " + table + " TO <role>.";
}

inline std::string missing(const std::string& table, const std::string& engine) {
    return engine == "ScyllaDB" ? "ScyllaDB has no " + table + "." : "This server has no " + table + "; it needs Cassandra 4.0 or later.";
}

// The schema version most nodes report, and the nodes that report another one.
inline std::pair<std::string, std::vector<Node>> schema(const std::vector<Node>& nodes) {
    std::map<std::string, int> counts;
    for (const auto& n : nodes) ++counts[n.schemaVersion];
    std::string common;
    int best = -1;
    for (const auto& [version, count] : counts) if (count > best) { best = count; common = version; }
    std::vector<Node> off;
    for (const auto& n : nodes) if (n.schemaVersion != common) off.push_back(n);
    return {common, off};
}

inline InsightReport report(const Reading& reading) {
    auto nodes = reading.nodes;
    std::ranges::stable_sort(nodes, [](const Node& a, const Node& b) {
        return std::tie(a.dataCenter, a.rack, a.address) < std::tie(b.dataCenter, b.rack, b.address);
    });
    const auto [common, disagreeing] = schema(nodes);
    std::vector<std::string> centers, versions, tokens, schemas;
    for (const auto& n : nodes) {
        if (std::ranges::find(centers, n.dataCenter) == centers.end()) centers.push_back(n.dataCenter);
        if (std::ranges::find(versions, n.version) == versions.end()) versions.push_back(n.version);
        if (std::ranges::find(tokens, std::to_string(n.tokens)) == tokens.end()) tokens.push_back(std::to_string(n.tokens));
        if (std::ranges::find(schemas, n.schemaVersion) == schemas.end()) schemas.push_back(n.schemaVersion);
    }
    std::vector<std::string> perCenter, offAddresses;
    for (const auto& dc : centers)
        perCenter.push_back(dc + " (" + std::to_string(std::ranges::count_if(nodes, [&](const Node& n) { return n.dataCenter == dc; })) + ")");
    for (const auto& n : disagreeing) offAddresses.push_back(n.address);
    int tabletTotal = 0;
    for (const auto& t : reading.tablets) tabletTotal += t.tablets;
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"Engine", reading.engine}, {"Nodes", CqlTrace::grouped(static_cast<long long>(nodes.size()))}, {"Data centers", joined(perCenter)},
        {"Releases", joined(versions)},
        {"Schema", nodes.empty() ? "" : disagreeing.empty() ? "All nodes agree (" + shortId(common) + ")" :
            std::to_string(schemas.size()) + " versions: " + joined(offAddresses) + " disagree"},
        {"Tokens per node", joined(tokens)},
        {"Tablets", reading.tablets.empty() ? "" : CqlTrace::grouped(tabletTotal) + " in " + CqlTrace::grouped(static_cast<long long>(reading.tablets.size())) + " tables"}});

    // The card: one row of node cards per data center, then each table's tablets split by node.
    constexpr double width = 860, left = 130, cardWidth = 230, cardHeight = 60, gap = 10;
    const int perRow = static_cast<int>((width - left + gap) / (cardWidth + gap));
    Figure figure{width, 0, {}};
    double y = 0;
    for (size_t index = 0; index < centers.size(); ++index) {
        const auto& dc = centers[index];
        std::vector<Node> here;
        for (const auto& n : nodes) if (n.dataCenter == dc && here.size() < 60) here.push_back(n);
        figure.marks.push_back({"Text", 0, y + 4, left - 10, 0, "ink", dc.empty() ? "(no data center)" : dc, "", "", 12.5, true});
        figure.marks.push_back({"Text", 0, y + 22, left - 10, 0, "muted", std::to_string(here.size()) + (here.size() == 1 ? " node" : " nodes"), "", "", 11.5});
        for (size_t i = 0; i < here.size(); ++i) {
            const auto& n = here[i];
            const double x = left + static_cast<double>(i % perRow) * (cardWidth + gap), top = y + static_cast<double>(i / perRow) * (cardHeight + gap);
            const bool off = n.schemaVersion != common;
            const auto tip = n.address + (n.local ? " (the node this connection reads)" : "") + " · " + n.dataCenter + " / " + n.rack + " · release " + n.version +
                " · " + std::to_string(n.tokens) + " tokens · host " + n.hostId + " · schema " + n.schemaVersion + (off ? " · disagrees with the other nodes" : "");
            figure.marks.push_back({"Rect", x, top, cardWidth, cardHeight, off ? "accent" : Figures::series(static_cast<int>(index % 6)), "", "", tip});
            figure.marks.push_back({"Text", x + 10, top + 6, cardWidth - 16, 0, "on", n.address + (n.local ? "  · this node" : ""), "", tip, 12.5, true});
            figure.marks.push_back({"Text", x + 10, top + 24, cardWidth - 16, 0, "on", n.rack + " · " + n.version + " · " + std::to_string(n.tokens) + " tokens", "", tip, 11});
            figure.marks.push_back({"Text", x + 10, top + 40, cardWidth - 16, 0, "on", "host " + shortId(n.hostId) + " · schema " + shortId(n.schemaVersion), "", tip, 11});
        }
        y += std::max<size_t>(1, (here.size() + perRow - 1) / perRow) * (cardHeight + gap) + 8;
    }
    std::map<std::string, std::string> labels;
    for (const auto& n : nodes) labels[n.hostId] = n.address;
    std::vector<std::string> hosts;
    for (const auto& t : reading.tablets)
        for (const auto& [host, count] : t.replicas) if (std::ranges::find(hosts, host) == hosts.end()) hosts.push_back(host);
    std::ranges::sort(hosts);
    const auto host = [&](const std::string& id) { return labels.contains(id) ? labels.at(id) : shortId(id); };
    if (!reading.tablets.empty()) {
        figure.marks.push_back({"Text", 0, y + 6, width, 0, "ink", "Tablet replicas per node, by table", "", "", 12.5, true});
        std::vector<Figures::BarRow> rows;
        for (size_t i = 0; i < reading.tablets.size() && i < 30; ++i) {
            const auto& t = reading.tablets[i];
            int total = 0;
            for (const auto& [h, count] : t.replicas) total += count;
            total = std::max(1, total);
            Figures::BarRow row{t.keyspace + "." + t.table, {}, CqlTrace::grouped(t.tablets) + (t.tablets == 1 ? " tablet" : " tablets")};
            for (size_t h = 0; h < hosts.size(); ++h)
                if (t.replicas.contains(hosts[h]))
                    row.segments.push_back({static_cast<double>(t.replicas.at(hosts[h])) / total, Figures::series(static_cast<int>(h % 6)),
                        host(hosts[h]) + ": " + CqlTrace::grouped(t.replicas.at(hosts[h])) + " of " + CqlTrace::grouped(total) + " tablet replicas"});
            rows.push_back(std::move(row));
        }
        auto drawn = Figures::bars(rows, width, 240);
        for (auto mark : drawn.marks) { mark.y += y + 28; figure.marks.push_back(std::move(mark)); }
        y += 28 + drawn.height;
    }
    figure.height = y + 4;
    if (!nodes.empty()) result.figure = std::move(figure);

    auto table = Figures::table({"Address", "Data center", "Rack", "Release", "Tokens", "Host ID", "Schema version", "Agrees"});
    for (const auto& n : nodes)
        Figures::addRow(table, {n.address + (n.local ? " (this node)" : ""), n.dataCenter, n.rack, n.version, std::to_string(n.tokens), n.hostId, n.schemaVersion,
            n.schemaVersion == common ? "Yes" : "No"});
    auto tablets = Figures::table({"Keyspace", "Table", "Tablets", "Replicas by node"});
    for (const auto& t : reading.tablets) {
        std::vector<std::pair<std::string, int>> spread;
        for (const auto& [h, count] : t.replicas) spread.emplace_back(host(h), count);
        std::ranges::sort(spread);
        std::vector<std::string> parts;
        for (const auto& [name, count] : spread) parts.push_back(name + ": " + CqlTrace::grouped(count));
        Figures::addRow(tablets, {t.keyspace, t.table, CqlTrace::grouped(t.tablets), joined(parts)});
    }
    result.caption = !disagreeing.empty()
        ? "Warning: nodes disagree about the schema. " + joined(offAddresses) + (disagreeing.size() == 1 ? " reports" : " report") +
            " a different schema version from the rest. A few seconds of disagreement after a schema change is normal; if it lasts, those nodes are missing schema changes and queries can fail on them."
        : "Each card is a node, grouped by data center. All " + CqlTrace::grouped(static_cast<long long>(nodes.size())) + (nodes.size() == 1 ? " node" : " nodes") +
            " report the same schema version.";
    if (!reading.tablets.empty()) result.caption += " Each tablet bar shows how a table's tablet replicas are spread over the nodes.";
    result.sections.push_back({"Nodes", "From system.local (this node) and system.peers_v2 or system.peers (the others), as this node sees them.", std::move(table)});
    result.sections.push_back({"Tablets", reading.tablets.empty() ? reading.tabletNote :
        "From system.tablets: one row per tablet, with the nodes (and shards) holding its replicas. Tables in " + reading.keyspace + " are listed with the rest of the cluster's.",
        std::move(tablets)});
    return result;
}

// ---- Hot spots ----

struct Spot { std::string kind, table; long long size = 0; std::string partition, clustering, column; long long rows = 0; std::string written; };
struct Spots {
    std::string engine, keyspace;
    std::vector<Spot> items;
    // Records for other keyspaces on this node.
    int elsewhere = 0;
    std::string note;
};

inline const std::string scyllaOnly = "system.large_partitions, large_rows and large_cells are ScyllaDB tables. Cassandra reports large partitions as warnings in its log during compaction (compaction_large_partition_warning_threshold), and nodetool tablehistograms shows partition sizes.";

inline InsightReport hotSpots(const Spots& spots) {
    std::vector<Spot> partitions, rows, cells;
    for (const auto& s : spots.items) (s.kind == "partition" ? partitions : s.kind == "row" ? rows : cells).push_back(s);
    for (auto* list : {&partitions, &rows, &cells}) std::ranges::stable_sort(*list, [](const Spot& a, const Spot& b) { return a.size > b.size; });
    const bool scylla = spots.engine == "ScyllaDB";
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"Keyspace", spots.keyspace},
        {"Large partitions", scylla ? CqlTrace::grouped(static_cast<long long>(partitions.size())) : ""},
        {"Large rows", scylla ? CqlTrace::grouped(static_cast<long long>(rows.size())) : ""},
        {"Large cells", scylla ? CqlTrace::grouped(static_cast<long long>(cells.size())) : ""},
        {"Largest partition", partitions.empty() ? "" : Figures::bytes(static_cast<double>(partitions[0].size)) + " in " + partitions[0].table + " (" + partitions[0].partition + ")"},
        {"In other keyspaces", spots.elsewhere > 0 ? CqlTrace::grouped(spots.elsewhere) : ""}});
    struct Largest { std::string table; long long size = 0; int count = 0; };
    std::vector<Largest> byTable;
    for (const auto& s : spots.items) {
        auto at = std::ranges::find(byTable, s.table, &Largest::table);
        if (at == byTable.end()) byTable.push_back({s.table, s.size, 1});
        else { at->size = std::max(at->size, s.size); ++at->count; }
    }
    std::ranges::stable_sort(byTable, [](const Largest& a, const Largest& b) { return a.size > b.size; });
    if (byTable.size() > 20) byTable.resize(20);
    if (!byTable.empty()) {
        const double top = std::max<double>(1, static_cast<double>(byTable[0].size));
        std::vector<Figures::BarRow> bars;
        for (const auto& t : byTable)
            bars.push_back({t.table, {{static_cast<double>(t.size) / top, "accent", t.table + ": largest record " + Figures::bytes(static_cast<double>(t.size))}},
                Figures::bytes(static_cast<double>(t.size)) + " · " + CqlTrace::grouped(t.count)});
        result.figure = Figures::bars(bars, 860);
    }
    result.caption = !scylla ? scyllaOnly : !spots.note.empty() ? spots.note
        : spots.items.empty() ? "Nothing in " + spots.keyspace + " is over ScyllaDB's warning thresholds on this node."
        : "Each bar is a table's largest recorded partition, row or cell. ScyllaDB records them when it writes an SSTable holding one over its warning thresholds; a record goes when its SSTable is compacted away.";
    auto partitionTable = Figures::table({"Table", "Partition key", "Size", "Rows", "Written"});
    for (const auto& s : partitions) Figures::addRow(partitionTable, {s.table, s.partition, Figures::bytes(static_cast<double>(s.size)), s.rows > 0 ? CqlTrace::grouped(s.rows) : "", s.written});
    auto rowTable = Figures::table({"Table", "Partition key", "Clustering key", "Size", "Written"});
    for (const auto& s : rows) Figures::addRow(rowTable, {s.table, s.partition, s.clustering, Figures::bytes(static_cast<double>(s.size)), s.written});
    auto cellTable = Figures::table({"Table", "Partition key", "Clustering key", "Column", "Size", "Written"});
    for (const auto& s : cells) Figures::addRow(cellTable, {s.table, s.partition, s.clustering, s.column, Figures::bytes(static_cast<double>(s.size)), s.written});
    const auto note = [&](const std::string& table, const std::string& threshold) {
        return !scylla ? scyllaOnly : !spots.note.empty() ? spots.note : "From system." + table + ": records over " + threshold + ".";
    };
    result.sections.push_back({"Partitions", note("large_partitions", "compaction_large_partition_warning_threshold_mb or compaction_rows_count_warning_threshold"), std::move(partitionTable)});
    result.sections.push_back({"Rows", note("large_rows", "compaction_large_row_warning_threshold_mb"), std::move(rowTable)});
    result.sections.push_back({"Cells", note("large_cells", "compaction_large_cell_warning_threshold_mb or compaction_collection_elements_count_warning_threshold"), std::move(cellTable)});
    return result;
}

// ---- Node health ----

// What a node's virtual tables said, each table with a note when it couldn't be read.
struct Health {
    std::string engine;
    std::optional<Result> pools, caches, tasks, clients, runtime;
    std::map<std::string, std::string> notes;
};

inline std::string field(const Result& table, size_t row, const std::string& column) {
    const auto at = std::ranges::find(table.columns, column);
    if (at == table.columns.end() || row >= table.rows.size()) return "";
    const auto index = static_cast<size_t>(at - table.columns.begin());
    return table.isNull(row, index) || index >= table.rows[row].size() ? "" : table.rows[row][index];
}

inline double numberAt(const Result& table, size_t row, const std::string& column) { return ServerFacts::number(field(table, row, column)).value_or(0); }

// "87.7%" from a hit ratio between 0 and 1, or empty when the cache has had no requests (NaN).
inline std::string hitRatio(const std::string& ratio) {
    const auto value = ServerFacts::number(ratio);
    if (!value) return "";
    auto text = Figures::format("%.1f", *value * 100);
    if (text.ends_with(".0")) text.resize(text.size() - 2);
    return text + "%";
}

inline InsightReport nodeHealth(const Health& health) {
    const bool scylla = health.engine == "ScyllaDB";
    const Result empty;
    const auto& pools = health.pools ? *health.pools : empty;
    const auto& caches = health.caches ? *health.caches : empty;
    const auto& tasks = health.tasks ? *health.tasks : empty;
    const auto& clients = health.clients ? *health.clients : empty;
    const auto& runtime = health.runtime ? *health.runtime : empty;
    const auto runtimeValue = [&](const std::string& group, const std::string& item) {
        for (size_t r = 0; r < runtime.rows.size(); ++r)
            if (field(runtime, r, "group") == group && field(runtime, r, "item") == item) return field(runtime, r, "value");
        return std::string();
    };
    double pending = 0, blocked = 0;
    std::vector<std::string> waiting;
    for (size_t r = 0; r < pools.rows.size(); ++r) {
        pending += numberAt(pools, r, "pending_tasks");
        blocked += numberAt(pools, r, "blocked_tasks");
        if (numberAt(pools, r, "pending_tasks") > 0) waiting.push_back(field(pools, r, "name"));
    }
    const auto cacheRatio = [&](const std::string& name) {
        for (size_t r = 0; r < caches.rows.size(); ++r) if (field(caches, r, "name") == name) return hitRatio(field(caches, r, "hit_ratio"));
        return std::string();
    };
    const auto hits = ServerFacts::number(runtimeValue("cache", "hits")), misses = ServerFacts::number(runtimeValue("cache", "misses"));
    const auto used = ServerFacts::number(runtimeValue("memory", "used")), total = ServerFacts::number(runtimeValue("memory", "total"));
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"Engine", health.engine},
        {"Pending tasks", health.pools ? CqlTrace::grouped(static_cast<long long>(pending)) + (waiting.empty() ? "" : " in " + joined(waiting)) : ""},
        {"Blocked tasks", health.pools ? CqlTrace::grouped(static_cast<long long>(blocked)) : ""},
        {"Key cache hit rate", cacheRatio("keys")}, {"Row cache hit rate", cacheRatio("rows")},
        {"Cache hit rate", ServerFacts::hitRate(hits, misses)},
        {"Memory used", used && total ? Figures::bytes(*used) + " of " + Figures::bytes(*total) : ""},
        {"Uptime", runtimeValue("generic", "uptime")},
        {"Running compactions", health.tasks ? CqlTrace::grouped(static_cast<long long>(tasks.rows.size())) : ""},
        {"Client connections", health.clients ? CqlTrace::grouped(static_cast<long long>(clients.rows.size())) : ""}});

    // The figure: cache hit rates, and thread pools that have work waiting.
    std::vector<Figures::BarRow> bars;
    for (size_t r = 0; r < caches.rows.size(); ++r) {
        const auto name = field(caches, r, "name");
        const auto ratio = ServerFacts::number(field(caches, r, "hit_ratio"));
        const auto requests = numberAt(caches, r, "request_count");
        const auto shown = hitRatio(field(caches, r, "hit_ratio"));
        bars.push_back({name + " cache", {{ratio.value_or(0), "teal", name + " cache: " + (shown.empty() ? "no requests yet" : shown)}},
            requests > 0 ? shown + " of " + CqlTrace::grouped(static_cast<long long>(requests)) : "no requests"});
    }
    if (hits && misses && *hits + *misses > 0)
        bars.push_back({"Row cache", {{*hits / (*hits + *misses), "teal", "Row cache: " + ServerFacts::hitRate(hits, misses) + " hits"}}, ServerFacts::hitRate(hits, misses) + " hits"});
    static const std::array<std::pair<std::string, std::string>, 2> gauges{{{"memory", "Memory"}, {"cache", "Cache memory"}}};
    for (const auto& [group, label] : gauges) {
        const auto amount = ServerFacts::number(runtimeValue(group, group == "memory" ? "used" : "memory_used"));
        const auto limit = ServerFacts::number(runtimeValue(group, group == "memory" ? "total" : "memory_total"));
        if (amount && limit && *limit > 0)
            bars.push_back({label, {{*amount / *limit, "series:1", label + ": " + Figures::bytes(*amount) + " of " + Figures::bytes(*limit)}}, Figures::bytes(*amount)});
    }
    std::vector<size_t> busy;
    for (size_t r = 0; r < pools.rows.size(); ++r)
        if (numberAt(pools, r, "pending_tasks") > 0 || numberAt(pools, r, "blocked_tasks") > 0 || numberAt(pools, r, "active_tasks") > 0) busy.push_back(r);
    std::ranges::stable_sort(busy, [&](size_t a, size_t b) { return numberAt(pools, a, "pending_tasks") > numberAt(pools, b, "pending_tasks"); });
    if (busy.size() > 12) busy.resize(12);
    for (const auto r : busy) {
        const double active = numberAt(pools, r, "active_tasks"), queued = numberAt(pools, r, "pending_tasks"), stuck = numberAt(pools, r, "blocked_tasks");
        const double limit = std::max({1.0, numberAt(pools, r, "active_tasks_limit"), active + queued + stuck});
        bars.push_back({field(pools, r, "name"), {{active / limit, "series:0", CqlTrace::grouped(static_cast<long long>(active)) + " active"},
            {queued / limit, "warn", CqlTrace::grouped(static_cast<long long>(queued)) + " pending"}, {stuck / limit, "accent", CqlTrace::grouped(static_cast<long long>(stuck)) + " blocked"}},
            CqlTrace::grouped(static_cast<long long>(active)) + " · " + CqlTrace::grouped(static_cast<long long>(queued)) + " · " + CqlTrace::grouped(static_cast<long long>(stuck))});
    }
    if (!bars.empty()) result.figure = Figures::bars(bars, 860);
    result.caption = scylla
        ? "ScyllaDB has no thread pool or compaction virtual tables; its cache and memory counters come from system.runtime_info, and connected clients from system.clients."
        : "Caches are drawn by hit rate. A thread pool with pending or blocked tasks is where this node is falling behind (bars: active, pending, blocked). Read from Cassandra 4.0+ virtual tables in system_views.";

    std::vector<size_t> order(pools.rows.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::ranges::stable_sort(order, [&](size_t a, size_t b) {
        return std::make_tuple(-numberAt(pools, a, "pending_tasks"), -numberAt(pools, a, "blocked_tasks"), field(pools, a, "name")) <
               std::make_tuple(-numberAt(pools, b, "pending_tasks"), -numberAt(pools, b, "blocked_tasks"), field(pools, b, "name"));
    });
    auto poolTable = Figures::table({"Pool", "Active", "Pending", "Blocked now", "Blocked all time", "Completed"});
    for (const auto r : order)
        Figures::addRow(poolTable, {field(pools, r, "name"), field(pools, r, "active_tasks"), field(pools, r, "pending_tasks"), field(pools, r, "blocked_tasks"),
            field(pools, r, "blocked_tasks_all_time"), field(pools, r, "completed_tasks")});
    auto cacheTable = Figures::table({"Cache", "Hit rate", "Requests", "Entries", "Size", "Capacity"});
    for (size_t r = 0; r < caches.rows.size(); ++r)
        Figures::addRow(cacheTable, {field(caches, r, "name"), hitRatio(field(caches, r, "hit_ratio")), field(caches, r, "request_count"), field(caches, r, "entry_count"),
            Figures::bytes(numberAt(caches, r, "size_bytes")), Figures::bytes(numberAt(caches, r, "capacity_bytes"))});
    auto taskTable = Figures::table({"Keyspace", "Table", "Kind", "Progress"});
    for (size_t r = 0; r < tasks.rows.size(); ++r) {
        const double done = numberAt(tasks, r, "progress"), all = numberAt(tasks, r, "total");
        const auto unit = field(tasks, r, "unit");
        const auto amount = [&](double v) { return unit == "bytes" ? Figures::bytes(v) : CqlTrace::grouped(static_cast<long long>(v)) + (unit.empty() ? "" : " " + unit); };
        Figures::addRow(taskTable, {field(tasks, r, "keyspace_name"), field(tasks, r, "table_name"), field(tasks, r, "kind"),
            all > 0 ? Figures::format("%.0f", done / all * 100) + "% · " + amount(done) + " of " + amount(all) : amount(done)});
    }
    struct Group { std::string user, driver; long long connections = 0; double requests = 0; };
    std::vector<Group> groups;
    const bool counted = std::ranges::find(clients.columns, "request_count") != clients.columns.end();
    for (size_t r = 0; r < clients.rows.size(); ++r) {
        auto driver = field(clients, r, "driver_name");
        if (!field(clients, r, "driver_version").empty()) driver += (driver.empty() ? "" : " ") + field(clients, r, "driver_version");
        const auto user = field(clients, r, "username");
        auto at = std::ranges::find_if(groups, [&](const Group& g) { return g.user == user && g.driver == driver; });
        if (at == groups.end()) { groups.push_back({user, driver}); at = groups.end() - 1; }
        ++at->connections;
        at->requests += numberAt(clients, r, "request_count");
    }
    std::ranges::stable_sort(groups, [](const Group& a, const Group& b) { return a.connections != b.connections ? a.connections > b.connections : a.user < b.user; });
    auto clientTable = Figures::table({"User", "Driver", "Connections", "Requests"});
    for (const auto& g : groups)
        Figures::addRow(clientTable, {g.user, g.driver, CqlTrace::grouped(g.connections), counted ? CqlTrace::grouped(static_cast<long long>(g.requests)) : ""});
    auto runtimeTable = Figures::table({"Group", "Item", "Value"});
    for (size_t r = 0; r < runtime.rows.size(); ++r) Figures::addRow(runtimeTable, {field(runtime, r, "group"), field(runtime, r, "item"), field(runtime, r, "value")});
    const auto note = [&](const std::string& key, const std::string& fallback) { return health.notes.contains(key) ? health.notes.at(key) : fallback; };
    result.sections.push_back({"Thread pools", note("pools", "From system_views.thread_pools: work each stage is doing, waiting for, and refused."), std::move(poolTable)});
    result.sections.push_back({"Caches", note("caches", "From system_views.caches: key, row, counter and chunk caches."), std::move(cacheTable)});
    result.sections.push_back({"Compactions", note("tasks", tasks.rows.empty() ? "No compactions or other SSTable tasks are running on this node." :
        "From system_views.sstable_tasks: compactions and other SSTable work running now."), std::move(taskTable)});
    result.sections.push_back({"Clients", note("clients", "Connections to this node by user and driver; the Server view lists each one."), std::move(clientTable)});
    if (scylla || health.runtime || health.notes.contains("runtime"))
        result.sections.push_back({"Runtime", note("runtime", "From system.runtime_info: ScyllaDB's cache, memory, memtable and gossip counters."), std::move(runtimeTable)});
    return result;
}
}  // namespace CqlCluster
