// `dbcowboy --check-cql`. Included inside main.cpp's anonymous namespace.
int runCqlCheck() {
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
                if (CqlSearch::dimensions("vector<float, 768>") != 768 || CqlSearch::dimensions("list<float>") != 0 ||
                    CqlSearch::scoreFunction("DOT_PRODUCT") != "similarity_dot_product" || CqlSearch::literal({1, -0.5}) != "[1, -0.5]" ||
                    CqlSearch::options("{class_name: sai, similarity_function: COSINE, target: embedding}") !=
                        std::map<std::string, std::string>{{"class_name", "sai"}, {"similarity_function", "COSINE"}, {"target", "embedding"}})
                    throw std::runtime_error("CQL vector helpers were wrong.");
                std::cout << cql.engine << " table discovery, key metadata, paging, typed values, server status, data model, tracing and search passed.\n";
            } else std::cout << "CQL read-only statement guard passed.\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
}
