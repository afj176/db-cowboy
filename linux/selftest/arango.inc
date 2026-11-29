// `dbcowboy --check-arango`. Included inside main.cpp's anonymous namespace.
int runArangoCheck() {
        try {
            const auto address = g_getenv("DBCOWBOY_TEST_ARANGO_URI");
            if (!address) throw std::runtime_error("Set DBCOWBOY_TEST_ARANGO_URI to the disposable ArangoDB fixture.");
            auto require = [](bool condition, const char* error) { if (!condition) throw std::runtime_error(error); };
            const ArangoWorkspace arango(address);
            const auto collections = arango.collections(nullptr);
            const auto shipments = std::ranges::find(collections, "shipments", &ArangoWorkspace::Collection::name);
            const auto routes = std::ranges::find(collections, "routes", &ArangoWorkspace::Collection::name);
            const auto depots = std::ranges::find(collections, "depots", &ArangoWorkspace::Collection::name);
            require(collections.size() == 4 && shipments != collections.end() && !shipments->edge &&
                depots != collections.end() && !depots->edge &&
                routes != collections.end() && routes->edge, "ArangoDB collection discovery failed.");
            const auto graphs = arango.graphs(nullptr);
            require(graphs.size() == 1 && graphs[0].name == "registry" && graphs[0].edges.size() == 1 &&
                graphs[0].edges[0].collection == "routes" && graphs[0].edges[0].from == std::vector<std::string>{"shipments"} &&
                graphs[0].edges[0].to == std::vector<std::string>{"warehouses"} &&
                graphs[0].orphanCollections == std::vector<std::string>{"depots"}, "ArangoDB graph metadata failed.");
            const auto orphan = arango.browse(*depots, 0, "", "", nullptr);
            require(orphan.documents.size() == 1 && orphan.documents.front().name == "overflow", "ArangoDB orphan collection browse failed.");
            const auto first = arango.browse(*shipments, 0, "", "", nullptr);
            const auto second = arango.browse(*shipments, 1, "", "", nullptr);
            require(first.more && first.documents.size() == 50 && !second.more && second.documents.size() == 3 &&
                second.documents.front().name == "051", "ArangoDB document paging failed.");
            const auto filtered = arango.browse(*shipments, 0, "state", R"("received")", nullptr);
            require(filtered.documents.size() == 1 && filtered.documents[0].name == "001" &&
                filtered.documents[0].json.find("null") != std::string::npos, "ArangoDB typed document filter failed.");
            const auto edges = arango.browse(*routes, 0, "_key", R"("audit")", nullptr);
            require(edges.documents.size() == 1 && edges.documents[0].name.find("shipments/001 → warehouses/western") != std::string::npos,
                "ArangoDB edge endpoints were lost.");
            const auto& target = edges.documents.front().to;
            require(target && target->identifier == "warehouses/western", "ArangoDB lost the edge link.");
            const auto destination = std::ranges::find(collections, target->collection, &ArangoWorkspace::Collection::name);
            require(destination != collections.end(), "ArangoDB could not find the edge destination collection.");
            const auto followed = arango.browse(*destination, 0, "_id", target->filterValue(), nullptr);
            require(followed.documents.size() == 1 && followed.documents.front().name == "western" && !followed.more,
                "Following the edge did not open the exact destination document.");
            const auto dangling = arango.browse(*routes, 0, "_key", R"("dangling")", nullptr);
            require(dangling.documents.size() == 1 && dangling.documents.front().to &&
                dangling.documents.front().to->collection == destination->name, "ArangoDB lost the missing vertex identifier.");
            const auto unavailable = arango.browse(*destination, 0, "_id", dangling.documents.front().to->filterValue(), nullptr);
            require(unavailable.documents.empty() && !unavailable.more, "A missing vertex matched another document.");
            std::cout << "ArangoDB collection discovery, documents, typed filters and named graphs passed.\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
}
