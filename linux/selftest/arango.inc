// `dbcowboy --check-arango`. Included inside main.cpp's anonymous namespace.
int runArangoCheck() {
        try {
            auto require = [](bool condition, const char* error) { if (!condition) throw std::runtime_error(error); };
            // AQL helpers that need no server: writes are found at any depth of the parsed tree.
            auto tree = [](const char* text) {
                std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
                json_parser_load_from_data(parser.get(), text, -1, nullptr);
                return std::unique_ptr<JsonNode, decltype(&json_node_unref)>(json_node_copy(json_parser_get_root(parser.get())), json_node_unref);
            };
            require(!ArangoWorkspace::modifies(tree(R"([{"type":"root","subNodes":[{"type":"for","subNodes":[{"type":"collection"}]},{"type":"return"}]}])").get()) &&
                ArangoWorkspace::modifies(tree(R"([{"type":"root","subNodes":[{"type":"let","subNodes":[{"type":"subquery","subNodes":[{"type":"remove"}]}]}]}])").get()) &&
                ArangoWorkspace::modifies(tree(R"([{"type":"root","subNodes":[{"type":"upsert"}]}])").get()),
                "AQL writes were not found in the parsed query.");
            require(json_object_get_size(json_node_get_object(ArangoWorkspace::bindParameters(" ").get())) == 0 &&
                json_object_has_member(json_node_get_object(ArangoWorkspace::bindParameters(R"({"@coll":"shipments"})").get()), "@coll"),
                "AQL bind parameters were not read.");
            for (const auto* invalid : {"[1]", "\"text\"", "{"}) {
                bool refused = false;
                try { ArangoWorkspace::bindParameters(invalid); } catch (const std::invalid_argument&) { refused = true; }
                require(refused, "Invalid AQL bind parameters were accepted.");
            }
            const auto plan = tree(R"([{"type":"SingletonNode","estimatedCost":1,"estimatedNrItems":1},
                {"type":"EnumerateCollectionNode","collection":"shipments","estimatedCost":55,"estimatedNrItems":53},
                {"type":"SubqueryStartNode","estimatedCost":56,"estimatedNrItems":53},
                {"type":"IndexNode","collection":"routes","indexes":[{"name":"edge","type":"edge"}],"estimatedCost":90,"estimatedNrItems":60},
                {"type":"SubqueryEndNode","estimatedCost":91,"estimatedNrItems":53},
                {"type":"LimitNode","offset":0,"limit":20,"estimatedCost":92,"estimatedNrItems":20},
                {"type":"ReturnNode","estimatedCost":112,"estimatedNrItems":20}])");
            const auto [steps, used] = ArangoWorkspace::planSteps(json_node_get_array(plan.get()));
            require(steps.size() == 6 && steps[0].label == "Full collection scan" && steps[0].fullScan && steps[0].detail == "shipments" &&
                steps[2].label == "Index lookup" && steps[2].depth == 1 && steps[2].detail == "routes · edge (edge)" &&
                steps[3].label == "End of subquery" && steps[3].depth == 0 && steps[4].detail == "offset 0, limit 20" &&
                used == std::vector<std::string>{"routes · edge (edge)"}, "AQL plan steps were not read in order with subqueries indented.");
            require(ArangoWorkspace::queryError(400, R"({"errorNum":1501,"errorMessage":"syntax error at position 1:5"})") ==
                    std::optional<std::string>("ArangoDB: syntax error at position 1:5") &&
                !ArangoWorkspace::queryError(500, R"({"errorNum":1501,"errorMessage":"x"})") &&
                !ArangoWorkspace::queryError(404, R"({"errorNum":1228,"errorMessage":"database not found"})"),
                "ArangoDB query errors were not reported with the server's message.");
            // The other engines' dialects: MySQL backticks and # comments, SQLite brackets, CQL $$ strings and // comments.
            auto kinds = [](const std::string& text, QueryLanguage language) {
                std::string result;
                for (const auto& span : highlightQuery(text, language)) result += "KSCNI"[static_cast<int>(span.syntax)];
                return result;
            };
            require(kinds("SELECT `a b`, 'it\\'s' # note\nFROM t", QueryLanguage::mysql) == "KISCK" &&
                kinds("SELECT [a b], \"c\" -- x\nFROM t", QueryLanguage::sqlite) == "KIICK" &&
                kinds("SELECT $$x$$ FROM t // y\nWHERE k = 1", QueryLanguage::cql) == "KSKCKN",
                "Engine SQL dialects were not highlighted by their own rules.");
            // Completion in the engine editors: catalog names first, then the language's keywords; nothing inside strings
            // or comments, and nothing after "table." since columns aren't in the catalog.
            const std::vector<EngineCompletion::Item> names{{"shipments", "shipments", "Collection"}, {"ships", "ships", "Collection"}};
            const auto offered = EngineCompletion::complete("FOR s IN sh", 11, QueryLanguage::aql, names);
            const auto keyword = EngineCompletion::complete("FOR s IN shipments RET", 22, QueryLanguage::aql, names);
            const auto mysql = EngineCompletion::complete("sel", 3, QueryLanguage::mysql, {});
            require(offered && offered->first == 9 && offered->second.size() == 3 && offered->second[0].label == "shipments" &&
                offered->second[1].label == "ships" && offered->second[2].label == "SHORTEST_PATH" &&
                keyword && keyword->second.size() == 1 && keyword->second[0].label == "RETURN" &&
                mysql && mysql->second.size() == 1 && mysql->second[0].label == "SELECT" &&
                !EngineCompletion::complete("RETURN 'sh", 10, QueryLanguage::aql, names) &&
                !EngineCompletion::complete("RETURN 1 // sh", 14, QueryLanguage::aql, names) &&
                EngineCompletion::complete("RETURN /* x */ sh", 17, QueryLanguage::aql, names)->second.size() == 3 &&
                EngineCompletion::complete("SELECT t.sh", 11, QueryLanguage::sqlite, names)->second.empty(),
                "Engine editor completion offered the wrong words.");
            const auto address = g_getenv("DBCOWBOY_TEST_ARANGO_URI");
            if (!address) throw std::runtime_error("Set DBCOWBOY_TEST_ARANGO_URI to the disposable ArangoDB fixture.");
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
            // AQL against the server: its parser decides what writes, and nothing that writes is sent to run.
            const auto parsed = arango.checkAql("FOR s IN shipments FILTER s.state == @state RETURN s", nullptr);
            require(parsed.collections == std::vector<std::string>{"shipments"} && parsed.parameters == std::vector<std::string>{"state"},
                "ArangoDB did not report the query's collections and parameters.");
            for (const auto* write : {"FOR s IN shipments UPDATE s WITH { seen: true } IN shipments",
                                      "LET gone = (FOR s IN shipments REMOVE s IN shipments RETURN 1) RETURN gone",
                                      "/* RETURN 1 */ INSERT { _key: 'x' } INTO shipments"}) {
                bool refused = false;
                try { arango.runAql(write, "", nullptr); }
                catch (const std::invalid_argument& error) { refused = std::string_view(error.what()).starts_with("This query changes data."); }
                require(refused, "A writing AQL query was sent.");
            }
            bool syntax = false, missing = false;
            try { arango.runAql("FOR s IN shipments RETRN s", "", nullptr); }
            catch (const std::runtime_error& error) { syntax = std::string_view(error.what()).find("RETRN") != std::string_view::npos; }
            try { arango.runAql("FOR s IN shipments FILTER s.state == @state RETURN s", "", nullptr); }
            catch (const std::invalid_argument& error) { missing = std::string_view(error.what()).find("@state") != std::string_view::npos; }
            require(syntax && missing, "An AQL syntax error or a missing bind parameter was not reported.");
            const auto received = arango.runAql("FOR s IN shipments FILTER s.state == @state RETURN s._key",
                R"({"state":"received","unused":1})", nullptr);
            require(received.rows.size() == 1 && received.rows[0].title == "001" && !received.more && received.scannedFull == 53,
                "An AQL query with a bind parameter returned the wrong rows or statistics.");
            const auto bounded = arango.runAql("FOR i IN 1..250 RETURN { i }", "", nullptr);
            require(bounded.rows.size() == ArangoWorkspace::aqlRowLimit && bounded.more, "AQL results were not limited to the first page.");
            const auto scan = arango.explainAql("FOR s IN shipments FILTER s.state == 'received' RETURN s", "", nullptr);
            const auto lookup = arango.explainAql("FOR s IN shipments FILTER s._key == @key RETURN s", R"({"key":"001"})", nullptr);
            require(std::ranges::any_of(scan.steps, [](const auto& step) { return step.fullScan && step.detail == "shipments"; }) &&
                !scan.steps.empty() && scan.steps.back().label == "Return" &&
                std::ranges::none_of(lookup.steps, &ArangoWorkspace::AqlStep::fullScan) &&
                std::ranges::any_of(lookup.indexes, [](const auto& index) { return index.find("primary") != std::string::npos; }),
                "The AQL plan did not show the full scan or the primary index.");
            auto hasFact = [](const ServerOverview& overview, const char* name) { return std::ranges::any_of(overview.facts, [&](const auto& fact) { return fact.name == name && !fact.value.empty(); }); };
            const auto status = arango.serverStatus(nullptr);
            require(hasFact(status, "Version") && std::ranges::any_of(status.facts, [](const auto& fact) { return fact.name == "Database" && fact.value == "cowboy_arango_fixture"; }) &&
                std::ranges::find(status.activity.columns, "AQL") != status.activity.columns.end() && !status.note.empty(), "ArangoDB server status failed.");
            // The graph explorer against the fixture's registry graph: one hop from a shipment, the dangling edge, then the
            // shortest path; and the first document of a vertex collection, as the explorer picks it.
            ArangoGraph explored;
            explored.graph = "registry";
            explored.start = "shipments/001";
            const auto [walk, walkParameters] = ArangoGraph::traversal("registry", "shipments/001", 1, "ANY");
            for (const auto& row : arango.runAql(walk, walkParameters, nullptr).rows) explored.merge(row.json);
            const auto [back, backParameters] = ArangoGraph::traversal("registry", "warehouses/western", 1, "ANY");
            for (const auto& row : arango.runAql(back, backParameters, nullptr).rows) explored.merge(row.json, false);
            ArangoGraph path;
            const auto [shortest, shortestParameters] = ArangoGraph::shortestPath("registry", "shipments/001", "warehouses/western");
            for (const auto& row : arango.runAql(shortest, shortestParameters, nullptr).rows) path.merge(row.json);
            const auto firstDocument = arango.runAql("FOR d IN @@source LIMIT 1 RETURN d._id", "{\"@source\": \"warehouses\"}", nullptr);
            require(explored.nodes.size() == 2 && explored.nodes.contains("shipments/001") && explored.nodes.contains("warehouses/western") &&
                explored.edges.size() == 1 && explored.edges.contains("routes/audit") && explored.missing == std::vector<std::string>{"warehouses/missing"} &&
                explored.selected == "shipments/001" && explored.nodes.at("warehouses/western").label == "western" && path.nodes.size() == 2 &&
                path.edges.size() == 1 && explored.report().figure && firstDocument.rows.size() == 1 && firstDocument.rows[0].json == "\"warehouses/western\"",
                "The ArangoDB graph explorer did not draw the fixture graph.");
            // A layout that is the same every time, keeps the centre fixed and stays in bounds.
            const std::vector<Figures::GraphNode> sampleNodes{{"a/1", "one", 0, true}, {"b/2", "two", 1}, {"b/3", "three", 1}};
            const std::vector<Figures::GraphEdge> sampleEdges{{"a/1", "b/2", ""}, {"b/3", "a/1", ""}};
            const auto placed = Figures::graphLayout(sampleNodes, sampleEdges), again = Figures::graphLayout(sampleNodes, sampleEdges);
            require(placed == again && placed.at("a/1") == std::pair{0.5, 0.5} && placed.at("b/2") != placed.at("b/3") &&
                std::ranges::all_of(placed, [](const auto& pair) { return pair.second.first >= 0 && pair.second.first <= 1 && pair.second.second >= 0 && pair.second.second <= 1; }),
                "The graph layout moved, drifted or left its bounds.");
            // Services: no Foxx services beyond the system ones, and the fixture's AQL function.
            const auto services = arango.services(nullptr);
            require(services.serviceNote.empty() && services.services.empty() && services.functionNote.empty() && services.functions.size() == 1 &&
                services.functions[0].name == "COWBOY::DOUBLE" && services.functions[0].deterministic &&
                services.functions[0].code.find("value * 2") != std::string::npos && ArangoServices::report(services).sections.at(1).table.rows.size() == 1,
                "ArangoDB services were read wrongly.");
            // Search: the cowboy_search database (arango-search.js) with an ArangoSearch view on a custom analyzer, a
            // search-alias view on an inverted index, and a cosine vector index when the server runs with --vector-index.
            {
                std::string searchAddress = address;
                const auto at = searchAddress.rfind("/cowboy_arango_fixture");
                require(at != std::string::npos, "The ArangoDB fixture URI doesn't name cowboy_arango_fixture.");
                searchAddress.replace(at, std::string("/cowboy_arango_fixture").size(), "/cowboy_search");
                const ArangoWorkspace searching(searchAddress);
                const auto targets = searching.searchTargets(nullptr);
                auto described = [](const ArangoSearch::View& view) {
                    std::vector<std::string> fields;
                    for (const auto& f : view.fields) fields.push_back(f.path + ":" + f.analyzer);
                    std::ranges::sort(fields);
                    return fields;
                };
                auto labels = [](const SearchHits::Search& search) {
                    std::vector<std::string> names;
                    for (const auto& hit : search.hits) names.push_back(hit.label);
                    return names;
                };
                require(targets.views.size() == 2 && targets.views[0].name == "notes_alias" && targets.views[0].type == "search-alias" &&
                    targets.views[1].name == "notes_view" && targets.views[1].type == "arangosearch" &&
                    described(targets.views[1]) == std::vector<std::string>{"body:cargo_words", "title:cargo_words"} &&
                    described(targets.views[0]) == std::vector<std::string>{"body:text_en", "title:text_en"} &&
                    std::ranges::any_of(targets.analyzers, [](const auto& a) { return a.name == "cowboy_search::cargo_words" && a.type == "text"; }) &&
                    std::ranges::any_of(targets.analyzers, [](const auto& a) { return a.name == "text_en"; }),
                    "ArangoDB search views were read wrongly.");
                const auto stemmed = searching.searchView(targets.views[1], "parcel shipment", 10, nullptr);
                auto aliased = labels(searching.searchView(targets.views[0], "customs", 10, nullptr));
                std::ranges::sort(aliased);
                const auto split = searching.tokens("text_en", "Parcels Shipped", nullptr);
                const auto textEn = std::ranges::find(targets.analyzers, std::string("text_en"), &ArangoSearch::Analyzer::name);
                const auto tokensReport = ArangoSearch::report(targets, nullptr, "", &*textEn, &split);
                require(stemmed.kind == "Text" && stemmed.measure == "BM25" && stemmed.hits.size() == 3 && stemmed.hits[0].label == "notes/customs" &&
                    std::ranges::all_of(stemmed.hits, [](const auto& h) { return h.score > 0; }) &&
                    stemmed.hits[0].score >= stemmed.hits[1].score && stemmed.hits[1].score >= stemmed.hits[2].score &&
                    std::ranges::any_of(stemmed.hits[0].fields, [](const auto& f) { return f.first == "title" && f.second == "Customs"; }) &&
                    aliased == std::vector<std::string>{"notes/customs", "notes/harbour"} && split == std::vector<std::string>{"parcel", "ship"} &&
                    tokensReport.sections.at(0).title == "Tokens" && tokensReport.sections[0].table.rows.size() == 2,
                    "ArangoDB view search was wrong.");
                if (!targets.vectors.empty()) {
                    const auto& index = targets.vectors.front();
                    const auto near = searching.searchVector(index, "[0, 1, 0]", 3, nullptr);
                    require(targets.vectors.size() == 1 && index.collection == "cargo" && index.field == "embedding" && index.metric == "cosine" && index.dimensions == 3 &&
                        near.kind == "Vector" && near.measure == "cosine similarity" && !near.lowerIsCloser &&
                        labels(near) == std::vector<std::string>{"cargo/east", "cargo/northeast", "cargo/north"} &&
                        std::ranges::all_of(near.hits, [](const auto& h) { return std::ranges::none_of(h.fields, [](const auto& f) { return f.first == "embedding"; }); }) &&
                        std::abs(near.hits[0].score - 1) < 1e-3, "ArangoDB vector search was wrong.");
                    try { (void)searching.searchVector(index, "[1, 0]", 3, nullptr); throw std::logic_error("A 2-number vector searched a 3-dimensional index."); }
                    catch (const std::invalid_argument& error) { require(std::string_view(error.what()).find("3 numbers") != std::string_view::npos, "The index's dimensions weren't explained."); }
                    std::cout << "ArangoDB vector search passed.\n";
                } else require(targets.vectorNote == ArangoSearch::vectorFlag, "ArangoDB without vector indexes wasn't explained.");
                const auto l2 = ArangoSearch::metric("l2");
                require(ArangoSearch::access("d", "a.b") == "d.`a`.`b`" && l2.function == "APPROX_NEAR_L2" && l2.lowerIsCloser && l2.measure == "L2 distance",
                    "ArangoDB search helpers were wrong.");
                try { (void)ArangoSearch::access("d", "a`b"); throw std::logic_error("A backtick in a field name was accepted."); }
                catch (const std::invalid_argument&) {}
            }
            std::cout << "ArangoDB collection discovery, documents, typed filters, named graphs, AQL, server status, the graph explorer, services and search passed.\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
}
