// `dbcowboy --check-cql`. Included inside main.cpp's anonymous namespace.
#include "cql_edits.inc"

int runCqlCheck() {
        const auto lower = [](std::string text) { for (auto& c : text) c = static_cast<char>(g_ascii_tolower(c)); return text; };
        try {
            CqlWorkspace::validate("/* fixture */ SELECT * FROM shipments WHERE note = 'a;''b'; -- trailing");
            for (const auto invalid : {"DELETE FROM shipments", "SELECT * FROM shipments; TRUNCATE shipments", "SELECT 'unclosed"}) {
                try { CqlWorkspace::validate(invalid); }
                catch (const std::exception&) { continue; }
                throw std::runtime_error("The CQL read-only guard accepted a prohibited statement.");
            }
            // The WHERE check: what Cassandra would refuse, explained before the query is sent.
            auto key = [](const char* name, const char* kind, int position, const char* order = "none") { return CqlModel::Column{name, kind, position, "int", order}; };
            const CqlModel::Model composite{"legs", {key("a", "partition_key", 0), key("b", "partition_key", 1), key("c1", "clustering", 0, "asc"),
                key("c2", "clustering", 1, "desc"), key("s", "static", -1), key("note", "regular", -1), key("tagged", "regular", -1)}, {"tagged"}};
            const std::pair<const char*, const char*> cases[] = {
                {"SELECT * FROM legs WHERE a = 1 AND b = 2", ""}, {"SELECT * FROM fleet.legs WHERE a = 1 AND b IN (2, 3) AND c1 = 1 AND c2 > 3", ""},
                {"SELECT * FROM legs", ""}, {"SELECT * FROM legs WHERE token(a, b) > 0", ""}, {"SELECT * FROM legs WHERE note = 'x' ALLOW FILTERING", ""},
                {"SELECT * FROM legs WHERE tagged = 1", ""}, {"SELECT * FROM other WHERE note = 1", ""}, {"SELECT * FROM legs WHERE (c1, c2) > (1, 2)", ""},
                {"SELECT * FROM legs WHERE a = 1", "partition key needs every column: b"},
                {"SELECT * FROM \"legs\" WHERE a = 1 AND b = 2 AND c2 = 3", "has to be restricted before c2"},
                {"SELECT * FROM legs WHERE a = 1 AND b = 2 AND c1 > 1 AND c2 = 3", "After a range on c1"},
                {"SELECT * FROM legs WHERE c1 = 1", "Without the partition key"},
                {"select * from LEGS where A = 1 and B = 2 and NOTE = 'where c1 = 1' -- and c2 = 2", "note isn't part of the primary key"}};
            for (const auto& [query, expected] : cases) {
                const auto problem = CqlModel::check(composite, query);
                if (*expected ? problem.find(expected) == std::string::npos : !problem.empty())
                    throw std::runtime_error(std::string("The CQL WHERE check was wrong for ") + query + ": " + problem);
            }
            if (CqlModel::indexTarget("values(tags)") != "tags" || CqlModel::indexTarget("\"Note\"") != "Note" ||
                CqlModel::target("SELECT x FROM \"Fleet\".legs") != std::pair<std::string, std::string>{"Fleet", "legs"} ||
                CqlModel::partitionQuery(composite) != "SELECT * FROM legs WHERE a = ? AND b = ?" ||
                CqlModel::report(composite, 60, 0).sections.at(0).table.rows.size() < 8)
                throw std::runtime_error("CQL index targets, query targets or the data model card were wrong.");
            const auto traced = CqlTrace::report({"10.0.0.1", 1200, "Execute CQL3 query", "now", {{"10.0.0.1", "Native-1", 10, "Parsing"},
                {"10.0.0.2", "Read-1", 300, "Read 3 live rows and 412 tombstone cells"}, {"10.0.0.2", "Read-1", 500, "Merged data from memtables and 2 sstables"},
                {"10.0.0.1", "Native-1", 900, "Sending response"}}});
            if (std::ranges::none_of(traced.facts, [](const auto& f) { return f.name == "Tombstones read" && f.value == "412"; }) ||
                std::ranges::none_of(traced.facts, [](const auto& f) { return f.name == "SSTables merged" && f.value == "2"; }) ||
                !traced.figure || std::ranges::none_of(traced.figure->marks, [](const auto& m) { return m.role == "accent"; }) || traced.sections.at(0).table.rows.size() != 4)
                throw std::runtime_error("The CQL trace report was wrong.");
            // Cells, cluster, hot spots, health, options and schema objects: the parts that don't need a server.
            if (CqlCells::literal("timestamp", "2024-03-01T06:30:00.0000000+00:00") != "1709274600000" || CqlCells::literal("timestamp", "1709274600000") != "1709274600000" ||
                CqlCells::literal("date", "1709251200") != "'2024-03-01'" || CqlCells::literal("date", "2024-03-01") != "'2024-03-01'" ||
                CqlCells::literal("blob", "0xFF0009 · 3 bytes") != "0xFF0009" || CqlCells::literal("blob", "0xFF00… · 40 bytes") ||
                CqlCells::literal("text", "O'Hara") != "'O''Hara'" || CqlCells::literal("int", "12; DROP") || CqlCells::literal("boolean", "True") != "true" ||
                CqlCells::literal("uuid", "a29acc73-5787-48ec-bfcb-c5a8acc2e4ac") != "a29acc73-5787-48ec-bfcb-c5a8acc2e4ac" || CqlCells::literal("frozen<list<int>>", "[1]"))
                throw std::runtime_error("CQL key literals were wrong.");
            if (CqlCells::unreadable("counter").find("Counters") == std::string::npos || CqlCells::unreadable("set<text>").find("collection") == std::string::npos ||
                CqlCells::unreadable("address").find("user-defined") == std::string::npos || !CqlCells::unreadable("frozen<address>").empty() ||
                !CqlCells::unreadable("vector<float, 3>").empty() || !CqlCells::unreadable("text").empty())
                throw std::runtime_error("CQL write time eligibility was wrong.");
            const auto lookup = CqlCells::lookup("fleet", composite, [](const std::string& name) -> std::optional<std::string> {
                if (name == "a") return "1"; if (name == "b") return "2"; if (name == "c1") return "3"; if (name == "c2") return "4"; if (name == "note") return "x";
                return std::nullopt;
            });
            if (!lookup.problem.empty() || lookup.statement != R"(SELECT WRITETIME("s"), TTL("s"), "s", WRITETIME("note"), TTL("note"), "note", WRITETIME("tagged"), TTL("tagged"), "tagged" FROM "fleet"."legs" WHERE "a" = 1 AND "b" = 2 AND "c1" = 3 AND "c2" = 4)" ||
                lookup.key != "a = 1, b = 2, c1 = 3, c2 = 4" || lookup.others.size() != 4 ||
                CqlCells::lookup("fleet", composite, [](const std::string& name) -> std::optional<std::string> { return name == "a" ? std::optional<std::string>("1") : std::nullopt; })
                    .problem.find("doesn't include b") == std::string::npos)
                throw std::runtime_error("The CQL write time lookup was wrong: " + lookup.statement + " " + lookup.problem);
            const auto cellReport = CqlCells::report("legs", "a = 1", {{"note", "Regular", "text", "x", 1700000000000000LL, 60, ""}, {"tagged", "Regular", "int", "NULL", std::nullopt, std::nullopt, ""}},
                1700000060000000LL);
            if (std::ranges::none_of(cellReport.facts, [](const auto& f) { return f.name == "Newest write" && f.value == "note: 2023-11-14 22:13:20 UTC"; }) ||
                cellReport.sections.at(0).table.rows[0][6] != "1 min 0 s left" ||
                CqlCells::describe({"note", "Regular", "text", "x", 1700000000000000LL, std::nullopt, ""}, 1700000060000000LL) != "Written 2023-11-14 22:13:20 UTC (1 min 0 s ago) · No TTL" ||
                CqlCells::levels()[0].name != "LOCAL_ONE" || CqlCells::explain("QUORUM").find("majority") == std::string::npos)
                throw std::runtime_error("The CQL cell report or consistency levels were wrong.");
            CqlCluster::Reading split{"Cassandra", "fleet", {{"10.0.0.1", "dc1", "r1", "5.0.2", 16, "h1", "s1", true}, {"10.0.0.2", "dc1", "r2", "5.0.2", 16, "h2", "s1", false},
                {"10.0.0.3", "dc2", "r1", "5.0.2", 16, "h3", "s2", false}}, {}, {}};
            const auto splitReport = CqlCluster::report(split);
            if (!splitReport.caption.starts_with("Warning: nodes disagree about the schema. 10.0.0.3 reports") || !splitReport.figure ||
                std::ranges::count_if(splitReport.figure->marks, [](const auto& m) { return m.role == "accent"; }) != 1 || splitReport.sections.at(0).table.rows.size() != 3 ||
                std::ranges::none_of(splitReport.facts, [](const auto& f) { return f.name == "Data centers" && f.value == "dc1 (2), dc2 (1)"; }))
                throw std::runtime_error("The CQL cluster card missed a schema disagreement.");
            if (CqlCluster::hotSpots({"Cassandra", "fleet", {}, 0, {}}).caption != CqlCluster::scyllaOnly || CqlCluster::hitRatio("0.877193") != "87.7%" ||
                !CqlCluster::hitRatio("NaN").empty() ||
                CqlSchema::entry("{class: org.apache.cassandra.db.compaction.TimeWindowCompactionStrategy, compaction_window_size: 6}", "compaction_window_size") != "6" ||
                CqlSchema::shortClass("org.apache.cassandra.io.compress.LZ4Compressor") != "LZ4Compressor" ||
                CqlSchema::pairs(CqlSchema::items("[a, b]"), CqlSchema::items("[int, map<text, int>]")) != "a int, b map<text, int>")
                throw std::runtime_error("CQL hot spot, cache or option helpers were wrong.");
            // Reviewed row edits: types, literals and statements (README, Cassandra and ScyllaDB row edits).
            CqlEditChecks::checkCqlEditsOffline();
            const auto address = std::getenv("DBCOWBOY_TEST_CQL_URI");
            if (address) {
                const CqlWorkspace cql(address);
                const auto catalogue = cql.discover(nullptr);
                const auto& tables = catalogue.tables.rows;
                if ((cql.engine == "Cassandra" && catalogue.cluster.empty()) || catalogue.version.empty() || tables.size() != 2 ||
                    tables[0] != std::vector<std::string>{"shipments", "3600", "864000"} || tables[1][0] != "warehouses")
                    throw std::runtime_error("CQL node metadata, table discovery, default TTL or GC grace failed.");
                if (cql.engine == "ScyllaDB" &&
                    (std::getenv("DBCOWBOY_TEST_SCYLLA_VERSION") ? !catalogue.version.starts_with("6.2") :
                        !catalogue.version.starts_with("Cassandra compatibility ")))
                    throw std::runtime_error("ScyllaDB version visibility was reported incorrectly.");
                const auto schema = cql.columns("shipments", {}, nullptr);
                const auto hasKey = [&](const std::string& name, const std::string& kind) {
                    return std::ranges::any_of(schema.rows.rows, [&](const auto& row) { return row[0] == name && row[1] == kind; });
                };
                if (!hasKey("depot", "partition_key") || !hasKey("sequence", "clustering"))
                    throw std::runtime_error("CQL partition or clustering keys were lost.");
                const auto indexes = cql.indexes("shipments", {}, nullptr);
                const auto unindexed = cql.indexes("warehouses", {}, nullptr);
                if (indexes.rows.columns != std::vector<std::string>{"Index", "Kind", "Target and options"} || indexes.rows.rows.size() != 1 ||
                    indexes.rows.rows[0][0] != "shipment_note_idx" || indexes.rows.rows[0][1].empty() ||
                    indexes.rows.rows[0][2].find("target: note") == std::string::npos ||
                    unindexed.rows.columns != indexes.rows.columns || !unindexed.rows.rows.empty() || !unindexed.next.empty())
                    throw std::runtime_error("CQL index metadata lost the index name, kind, target, or table scope.");
                const auto first = cql.browse("shipments", {}, nullptr);
                const auto last = cql.browse("shipments", first.next, nullptr);
                if (first.rows.rows.size() != 100 || first.next.empty() || last.rows.rows.size() != 5 || !last.next.empty())
                    throw std::runtime_error("CQL paging failed.");
                const auto typed = cql.query("SELECT packet,tags,note,ttl(packet) FROM shipments WHERE depot='western' AND sequence=1", {}, nullptr);
                if (typed.rows.rows.size() != 1 || typed.rows.rows[0][0] != "0xFF0009 · 3 bytes" ||
                    typed.rows.rows[0][1] != "[cold, checked]" || !typed.rows.isNull(0, 2) || std::stoi(typed.rows.rows[0][3]) <= 0)
                    throw std::runtime_error("CQL binary, collection, null or TTL decoding failed.");
                const auto status = cql.serverStatus(nullptr);
                if (std::ranges::none_of(status.facts, [&](const auto& fact) { return fact.name == "Engine" && fact.value == cql.engine; }) ||
                    std::ranges::none_of(status.facts, [](const auto& fact) { return fact.name == "Nodes" && fact.value == "1"; }) ||
                    status.note.empty() || (cql.engine == "Cassandra" && status.activity.rows.empty()))
                    throw std::runtime_error("CQL server status failed: " + status.note);
                // The data model of the fixture table, and a traced read of one partition.
                const auto shape = cql.model("shipments", nullptr);
                auto names = [](const std::vector<CqlModel::Column>& columns) { std::vector<std::string> n; for (const auto& c : columns) n.push_back(c.name); return n; };
                if (names(shape.partition()) != std::vector<std::string>{"depot"} || shape.clustering().size() != 1 || shape.clustering()[0].order != "asc" ||
                    names(shape.regular()) != std::vector<std::string>{"note", "packet", "tags"} || shape.indexed != std::vector<std::string>{"note"} ||
                    CqlModel::check(shape, "SELECT * FROM shipments WHERE sequence = 3").find("Without the partition key") == std::string::npos ||
                    !CqlModel::check(shape, "SELECT * FROM shipments WHERE note = 'Shipment 3'").empty())
                    throw std::runtime_error("The CQL data model was read wrongly.");
                const auto trace = cql.trace("SELECT * FROM shipments WHERE depot = 'western' LIMIT 5", nullptr);
                if (trace.events.empty() || trace.durationMicros <= 0 || !CqlTrace::report(trace).figure) throw std::runtime_error("The CQL trace was empty.");
                // Search: Cassandra's cowboy_search keyspace (cql-search.cql) has SAI indexes and vector columns; ScyllaDB 6 has
                // neither, so its fixture keyspace lists the ordinary index on note and explains vectors.
                const auto plainSearch = cql.searchTargets(nullptr);
                if (!plainSearch.vectors.empty() ||
                    std::ranges::none_of(plainSearch.indexes, [](const auto& i) { return i.table == "shipments" && i.target == "note" && !CqlSearch::sai(i.className); }) ||
                    CqlSearch::report(plainSearch, nullptr, "").caption != CqlSearch::noVectors)
                    throw std::runtime_error(cql.engine + " indexes were read wrongly.");
                if (cql.engine == "Cassandra") {
                    std::string searchAddress = address;
                    const auto at = searchAddress.rfind("/cowboy_cql_fixture");
                    if (at == std::string::npos) throw std::runtime_error("The CQL fixture URI doesn't name cowboy_cql_fixture.");
                    searchAddress.replace(at, std::string("/cowboy_cql_fixture").size(), "/cowboy_search");
                    const CqlWorkspace searching(searchAddress);
                    const auto targets = searching.searchTargets(nullptr);
                    const auto attached = std::ranges::count_if(targets.indexes, [](const auto& i) { return CqlSearch::sai(i.className); });
                    if (targets.vectors.size() != 2 || targets.vectors[0].table != "cargo" || targets.vectors[0].column != "embedding" ||
                        targets.vectors[0].dimensions != 3 || targets.vectors[0].index != "cargo_embedding" || targets.vectors[0].similarity != "COSINE" ||
                        targets.vectors[1].table != "loose" || targets.vectors[1].dimensions != 2 || !targets.vectors[1].index.empty() || attached != 2 ||
                        targets.keys.at("cargo") != std::vector<std::string>{"id"} || targets.others.at("cargo") != std::vector<std::string>{"kind", "title"})
                        throw std::runtime_error("Cassandra vector columns were read wrongly.");
                    const auto near = searching.searchVector(targets, targets.vectors[0], "[0, 1, 0]", 3, nullptr);
                    const auto nearReport = CqlSearch::report(targets, &near, "");
                    std::vector<std::string> labels;
                    for (const auto& hit : near.hits) labels.push_back(hit.label);
                    if (near.kind != "Vector" || near.measure != "similarity cosine" || near.lowerIsCloser ||
                        labels != std::vector<std::string>{"east", "northeast", "north"} || std::abs(near.hits[0].score - 1) > 1e-4 ||
                        near.hits[2].score >= near.hits[1].score ||
                        std::ranges::none_of(near.hits[0].fields, [](const auto& f) { return f.first == "title" && f.second == "dry crate east"; }) ||
                        nearReport.sections.at(0).table.rows.size() != 3 || nearReport.sections.at(1).table.rows.size() != 2)
                        throw std::runtime_error("Cassandra vector search was wrong.");
                    for (const auto& column : {targets.vectors[0], targets.vectors[1]}) {
                        try { (void)searching.searchVector(targets, column, "[1, 0]", 3, nullptr); throw std::logic_error("Cassandra accepted an impossible search on " + column.table + "."); }
                        catch (const std::invalid_argument&) {}
                    }
                }
                // The cluster card, hot spots, node health, table options, schema objects and write times read the cowboy_extras
                // keyspace (cql-extras.cql); ScyllaDB has tablets in cowboy_tablets and large partition records after a flush.
                const bool scylla = cql.engine == "ScyllaDB";
                const auto topology = cql.topology(nullptr);
                const auto clusterCard = CqlCluster::report(topology);
                if (topology.nodes.size() != 1 || !topology.nodes[0].local || topology.nodes[0].tokens <= 0 || topology.nodes[0].hostId.size() != 36 ||
                    topology.nodes[0].schemaVersion.size() != 36 || topology.nodes[0].dataCenter != "datacenter1" ||
                    clusterCard.caption.find("report the same schema version") == std::string::npos || !clusterCard.figure ||
                    (scylla ? std::ranges::none_of(topology.tablets, [&](const auto& t) {
                                  return t.keyspace == "cowboy_tablets" && t.table == "parcels" && t.tablets > 0 && t.replicas.contains(topology.nodes[0].hostId); }) ||
                              clusterCard.sections.at(1).table.rows.size() != topology.tablets.size()
                            : !topology.tablets.empty() || topology.tabletNote != CqlCluster::cassandraTablets))
                    throw std::runtime_error("The CQL cluster card was wrong: " + topology.tabletNote);
                std::string extrasAddress = address;
                extrasAddress.replace(extrasAddress.rfind("/cowboy_cql_fixture"), std::string("/cowboy_cql_fixture").size(), "/cowboy_extras");
                const CqlWorkspace extras(extrasAddress);
                const auto extraCatalogue = extras.discover(nullptr);
                std::vector<std::string> extraTables;
                for (const auto& row : extraCatalogue.tables.rows) extraTables.push_back(row[0]);
                if (extraTables != std::vector<std::string>{"depot_visits", "depots", "events", "readings"}) throw std::runtime_error("cowboy_extras tables were wrong.");
                const auto spots = extras.hotSpots(nullptr);
                const auto spotReport = CqlCluster::hotSpots(spots);
                if (scylla ? !spots.note.empty() || std::ranges::none_of(spots.items, [](const auto& s) {
                                 return s.kind == "partition" && s.table == "readings" && s.partition == "probe-1" && s.rows == 60 && s.size > 0; }) ||
                             spotReport.sections.at(0).table.rows.empty() || !spotReport.figure
                           : spotReport.caption != CqlCluster::scyllaOnly || !spots.items.empty())
                    throw std::runtime_error("CQL hot spots were wrong: " + spots.note);
                const auto health = extras.health(nullptr);
                const auto healthReport = CqlCluster::nodeHealth(health);
                const auto hasFact = [](const InsightReport& report, const std::string& name) { return std::ranges::any_of(report.facts, [&](const auto& f) { return f.name == name; }); };
                if (scylla ? !health.runtime || health.runtime->rows.empty() || !health.clients || health.clients->rows.empty() ||
                                 std::ranges::none_of(healthReport.sections, [](const auto& s) { return s.title == "Runtime" && !s.table.rows.empty(); }) ||
                                 !hasFact(healthReport, "Memory used") || health.notes.at("pools").find("one thread per core") == std::string::npos
                           : !health.pools || health.pools->rows.size() <= 5 || !health.caches ||
                                 std::ranges::none_of(health.caches->rows, [](const auto& r) { return r[0] == "keys"; }) || !health.tasks || !health.clients ||
                                 health.clients->rows.empty() || !health.notes.empty() || !healthReport.figure || !hasFact(healthReport, "Pending tasks"))
                    throw std::runtime_error("CQL node health was wrong" + (health.notes.empty() ? std::string() : ": " + health.notes.begin()->second));
                const auto options = extras.options("events", nullptr);
                const auto optionReport = CqlSchema::optionsReport(options);
                const auto fact = [](const InsightReport& report, const std::string& name) {
                    for (const auto& f : report.facts) if (f.name == name) return f.value;
                    return std::string();
                };
                const auto option = [&](const std::string& name) {
                    for (const auto& o : options.values) if (o.name == name) return o.value;
                    return std::string();
                };
                if (fact(optionReport, "Compaction") != "TimeWindowCompactionStrategy" || fact(optionReport, "Default TTL") != "7 days 0 h" ||
                    fact(optionReport, "Tombstones kept for") != "1 h 0 min" || fact(optionReport, "Caching") != "keys ALL, rows per partition 10" ||
                    !fact(optionReport, "Speculative retry").starts_with("95") || option("bloom_filter_fp_chance") != "0.05" ||
                    option("memtable_flush_period_in_ms") != "60000" || option("comment") != "Six-hour windows, kept a week" ||
                    options.replication.find("SimpleStrategy") == std::string::npos || options.durableWrites != "Yes" ||
                    optionReport.sections.at(0).table.rows.at(0)[0] != "compaction" ||
                    std::ranges::none_of(optionReport.sections.at(1).table.rows, [](const auto& r) { return r[0] == "compaction.compaction_window_unit" && r[1] == "HOURS"; }) ||
                    (scylla && (std::ranges::none_of(options.values, [](const auto& o) { return o.source == "ScyllaDB"; }) ||
                                fact(optionReport, "Tablets") != "Off: this keyspace uses vnodes")))
                    throw std::runtime_error("CQL table options were wrong: " + fact(optionReport, "Compaction") + " / " + option("bloom_filter_fp_chance"));
                const auto objects = extras.objects(nullptr);
                const auto objectReport = CqlSchema::objectsReport(objects);
                if (objects.types != std::vector<CqlSchema::UserType>{{"address", "street text, city text, zip int"}} || objects.views.size() != 1 ||
                    objects.views[0].name != "depots_by_manager" || objects.views[0].base != "depots" || objects.views[0].allColumns ||
                    lower(objects.views[0].where).find("manager is not") == std::string::npos ||
                    (scylla ? !objects.functions.empty() || !objects.aggregates.empty() || objectReport.sections.at(2).note.find(CqlSchema::scyllaFunctions) == std::string::npos
                            : objects.functions.size() != 1 || objects.functions[0].name != "capacity_add" || objects.functions[0].arguments != "total int, value int" ||
                              objects.functions[0].returns != "int" || objects.functions[0].language != "java" || !objects.functions[0].calledOnNull ||
                              objects.aggregates.size() != 1 || objects.aggregates[0].name != "total_capacity" || objects.aggregates[0].arguments != "int" ||
                              objects.aggregates[0].stateFunction != "capacity_add" || objects.aggregates[0].initialState != "0" || objects.describe.empty()) ||
                    !objects.describeNote.empty() || std::ranges::none_of(objects.describe, [](const auto& d) { return d.text.find("CREATE MATERIALIZED VIEW") != std::string::npos; }))
                    throw std::runtime_error("CQL schema objects were wrong: " + objects.describeNote);
                const auto shownIn = [](const Result& rows, size_t r) {
                    return [rows, r](const std::string& column) -> std::optional<std::string> {
                        const auto at = std::ranges::find(rows.columns, column);
                        if (at == rows.columns.end()) return std::nullopt;
                        const auto c = static_cast<size_t>(at - rows.columns.begin());
                        return rows.isNull(r, c) ? "NULL" : rows.rows[r][c];
                    };
                };
                const auto depots = extras.browse("depots", {}, nullptr).rows;
                const auto betaRow = static_cast<size_t>(std::ranges::find_if(depots.rows, [&](const auto& r) { return r[1] == "beta"; }) - depots.rows.begin());
                const auto beta = extras.cellTimes("depots", shownIn(depots, betaRow), "LOCAL_ONE", nullptr);
                const auto cellOf = [](const std::vector<CqlCells::Cell>& cells, const std::string& name) {
                    for (const auto& c : cells) if (c.column == name) return c;
                    throw std::runtime_error("No write time row for " + name + ".");
                };
                const auto manager = cellOf(beta.cells, "manager"), capacity = cellOf(beta.cells, "capacity"), street = cellOf(beta.cells, "address");
                if (beta.key != "region = west, name = beta" || cellOf(beta.cells, "region").kind != "Partition key" || manager.writeTime != 1700000100000000LL ||
                    !manager.ttl || *manager.ttl <= 0 || *manager.ttl > 86400 || manager.value != "Lee" || capacity.writeTime != 1700000000000000LL || capacity.ttl ||
                    street.writeTime || street.value != "NULL" || cellOf(beta.cells, "tags").note.find("collection") == std::string::npos ||
                    CqlCells::report("depots", beta.key, beta.cells, CqlCells::now()).sections.at(0).table.rows.size() != 6)
                    throw std::runtime_error("CQL write times were wrong.");
                const auto events = extras.browse("events", {}, nullptr).rows;
                const auto kind = cellOf(extras.cellTimes("events", shownIn(events, 0), "LOCAL_ONE", nullptr).cells, "kind");
                if (kind.writeTime != 1709274600000000LL || !kind.ttl || *kind.ttl <= 0 || *kind.ttl > 604800)
                    throw std::runtime_error("CQL write times by date and timestamp keys were wrong.");
                try {
                    (void)extras.cellTimes("depot_visits", [](const std::string& c) -> std::optional<std::string> {
                        return c == "name" ? std::optional<std::string>("alpha") : c == "visits" ? std::optional<std::string>("3") : std::nullopt; }, "LOCAL_ONE", nullptr);
                    throw std::logic_error("A counter table offered write times.");
                } catch (const std::invalid_argument& error) {
                    if (std::string(error.what()).find("no columns with a write time") == std::string::npos) throw;
                }
                // Read consistency: one node can answer QUORUM (a majority of one) but not TWO.
                if (extras.query("SELECT name FROM depots WHERE region = 'west'", {}, nullptr, "QUORUM").rows.rows.size() != 2)
                    throw std::runtime_error("A QUORUM read failed on one node.");
                try {
                    (void)extras.query("SELECT name FROM depots WHERE region = 'west'", {}, nullptr, "TWO");
                    throw std::logic_error("A read at TWO succeeded on one node.");
                } catch (const std::logic_error&) { throw; }
                catch (const std::exception& error) {
                    if (lower(error.what()).find("consistency") == std::string::npos) throw;
                }
                if (CqlSearch::dimensions("vector<float, 768>") != 768 || CqlSearch::dimensions("list<float>") != 0 ||
                    CqlSearch::scoreFunction("DOT_PRODUCT") != "similarity_dot_product" || CqlSearch::literal({1, -0.5}) != "[1, -0.5]" ||
                    CqlSearch::options("{class_name: sai, similarity_function: COSINE, target: embedding}") !=
                        std::map<std::string, std::string>{{"class_name", "sai"}, {"similarity_function", "COSINE"}, {"target", "embedding"}})
                    throw std::runtime_error("CQL vector helpers were wrong.");
                // DBCOWBOY_TEST_EDITS=1: reviewed row edits on cowboy_edits (cql-edits.cql) as cowboy_writer, and refused as the reader.
                const auto edits = std::getenv("DBCOWBOY_TEST_EDITS") && std::string(std::getenv("DBCOWBOY_TEST_EDITS")) == "1"
                    ? ", " + CqlEditChecks::checkCqlEdits(address) : std::string();
                std::cout << cql.engine << " table discovery, key metadata, paging, typed values, server status, data model, tracing, search, cluster, hot spots, node health, table options, schema objects, write times, read consistency" << edits << " passed.\n";
            } else std::cout << "CQL read-only statement guard passed.\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
}
