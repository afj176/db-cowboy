// `dbcowboy --check-cql`. Included inside main.cpp's anonymous namespace.
int runCqlCheck() {
        try {
            CqlWorkspace::validate("/* fixture */ SELECT * FROM shipments WHERE note = 'a;''b'; -- trailing");
            for (const auto invalid : {"DELETE FROM shipments", "SELECT * FROM shipments; TRUNCATE shipments", "SELECT 'unclosed"}) {
                try { CqlWorkspace::validate(invalid); }
                catch (const std::exception&) { continue; }
                throw std::runtime_error("The CQL read-only guard accepted a prohibited statement.");
            }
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
                std::cout << cql.engine << " table discovery, key metadata, paging, typed values and server status passed.\n";
            } else std::cout << "CQL read-only statement guard passed.\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
}
