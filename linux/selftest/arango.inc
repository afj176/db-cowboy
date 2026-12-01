// `dbcowboy --check-arango`. Included inside main.cpp's anonymous namespace.
// Reviewed document edits on cowboy_edits (.github/fixtures/arango-edits.js), run when DBCOWBOY_TEST_EDITS=1. The
// writer's address is the reader's with cowboy_writer / cowboy-arango-writer and database cowboy_edits. A batch is one
// stream transaction, so a conflict anywhere writes nothing.
std::string arangoDocumentEditChecks(const std::string& readerUri) {
    using DocumentEdits::Kind;
    using DocumentEdits::Change;
    const auto require = [](bool condition, const std::string& detail) { if (!condition) throw std::runtime_error("Document edits: " + detail); };
    // The reader's URI with another account (or the same one) and database.
    const auto derive = [&](const std::optional<std::pair<std::string, std::string>>& account, const std::string& database) {
        const auto start = readerUri.find("://") + 3;
        const auto slash = readerUri.find('/', start);
        const auto at = readerUri.rfind('@', slash);
        const auto userinfo = readerUri.substr(start, at - start);
        const auto host = readerUri.substr(at + 1, slash - at - 1);
        return readerUri.substr(0, start) + (account ? account->first + ":" + account->second : userinfo) + "@" + host + "/" + database;
    };
    const auto writerUri = derive(std::pair<std::string, std::string>{"cowboy_writer", "cowboy-arango-writer"}, "cowboy_edits");
    const auto raw = std::make_shared<const ArangoWorkspace>(writerUri);
    // AQL through the writer, for the reset and for someone else's concurrent change.
    const auto aql = [&](const std::string& query) {
        std::string body = "{\"query\":";
        DocumentEdits::escape(body, query.c_str());
        body += "}";
        const auto reply = raw->send("_api/cursor", "POST", body, {}, nullptr);
        if (reply.status < 200 || reply.status >= 300) throw std::runtime_error("Document edits: the writer's AQL failed: " + reply.body);
        auto parsed = DocumentEdits::parse(reply.body);
        return DocumentEdits::text(json_object_get_member(json_node_get_object(parsed.get()), "result"));
    };
    const auto reset = [&] {
        for (const auto* name : {"parcels", "depots", "routes"}) aql(std::string("FOR d IN ") + name + " REMOVE d IN " + name);
        aql(R"(FOR d IN [{"_key":"saddle","label":"Saddle","weight":2.5,"tags":["leather","brown"],"dims":{"w":40,"h":30},"active":true,"note":null},
            {"_key":"lasso","label":"Lasso","weight":0.1,"tags":[],"dims":{"length":12}},{"_key":"spurs","label":"Spurs"}] INSERT d INTO parcels)");
        aql(R"(FOR d IN [{"_key":"north","city":"Durango"},{"_key":"south","city":"Boise"}] INSERT d INTO depots)");
        aql(R"(FOR d IN [{"_key":"saddle-north","_from":"parcels/saddle","_to":"depots/north","miles":12},
            {"_key":"lasso-south","_from":"parcels/lasso","_to":"depots/south","miles":40}] INSERT d INTO routes)");
    };
    const auto refused = [&](const std::function<void()>& action, const std::string& expected, const std::string& what) {
        try { action(); }
        catch (const std::invalid_argument& error) {
            require(std::string_view(error.what()).find(expected) != std::string_view::npos, what + " was refused with the wrong message: " + error.what());
            return;
        }
        throw std::runtime_error("Document edits: " + what + " was not refused.");
    };
    const auto fails = [&](const std::function<void()>& apply, const std::string& what) -> DocumentEdits::ApplyError {
        try { apply(); }
        catch (const DocumentEdits::ApplyError& error) { return error; }
        throw std::runtime_error("Document edits: " + what + " was applied.");
    };
    const auto lines = [](const Change& change) {
        std::vector<std::string> out;
        for (const auto& line : change.diff()) out.push_back(line.text());
        return out;
    };
    const auto join = [](const std::vector<std::string>& parts) { std::string out; for (const auto& p : parts) out += (out.empty() ? "" : " / ") + p; return out; };
    const auto edit = [&](const ArangoDocumentEdits& editor, const DocumentEdits::Collection& target, const std::string& key,
                          const std::function<void(JsonObject*)>& change) {
        const auto snapshot = editor.snapshot(target, Kind::edit, key, nullptr);
        auto document = DocumentEdits::parse(*snapshot.originalShown);
        change(json_node_get_object(document.get()));
        return editor.check(target, snapshot, DocumentEdits::text(document.get(), true));
    };

    reset();
    std::vector<std::string> names;
    for (const auto& entry : raw->collections(nullptr)) names.push_back(entry.name);
    std::ranges::sort(names);
    require(names == std::vector<std::string>{"depots", "parcels", "routes"}, "cowboy_edits is not the fixture's database.");
    ArangoDocumentEdits editor(raw);
    require(!ArangoDocumentEdits::nonAtomic(nullptr), "ArangoDB batches must be atomic.");

    const auto parcels = editor.inspect("parcels", nullptr), routes = editor.inspect("routes", nullptr), system = editor.inspect("_graphs", nullptr);
    require(parcels.editable() && !parcels.edge && routes.editable() && routes.edge, "parcels or routes was read wrongly.");
    require(!system.editable() && system.readOnly.find("system collection") != std::string::npos, "A system collection was not refused: " + system.readOnly);

    // An edit: the diff (without _rev), the request with its If-Match.
    const auto changed = edit(editor, parcels, "saddle", [](JsonObject* document) {
        json_object_set_string_member(document, "label", "Saddle II");
        json_object_set_int_member(json_object_get_object_member(document, "dims"), "w", 41);
        json_object_remove_member(document, "note");
        json_object_set_string_member(document, "color", "brown");
        json_array_add_string_element(json_object_get_array_member(document, "tags"), "worn");
    });
    const auto diff = lines(changed);
    require(diff == std::vector<std::string>{"~ label: \"Saddle\" → \"Saddle II\"", "+ tags[2]: \"worn\"", "~ dims.w: 40 → 41", "− note: null",
        "+ color: \"brown\""}, "The field diff was wrong: " + join(diff));
    const auto plan = editor.plan(changed).at(0);
    require(plan.starts_with("PUT /_db/cowboy_edits/_api/document/parcels/saddle\nIf-Match: \"" + *changed.revision + "\"\n") &&
        plan.find("\"_rev\"") == std::string::npos && plan.find("\"label\":\"Saddle II\"") != std::string::npos, "The request was not shown exactly: " + plan);

    // Refusals before staging, edges' _from and _to among them.
    refused([&] {
        auto moved = *changed.originalShown;
        moved.replace(moved.find("\"saddle\""), 8, "\"saddle2\"");
        editor.check(parcels, changed, moved);
    }, "_key can't change", "Changing the _key");
    refused([&] { editor.check(parcels, std::nullopt, R"({"_id":"parcels/x"})"); }, "Leave out _id and _rev", "Inserting with an _id");
    refused([&] { editor.check(parcels, std::nullopt, R"({"_key":"no spaces"})"); }, "_key must be", "An invalid _key");
    refused([&] { editor.check(parcels, std::nullopt, R"({"_from":"parcels/saddle"})"); }, "only edges have _from and _to", "_from on a document");
    refused([&] { editor.check(routes, std::nullopt, R"({"_to":"depots/north"})"); }, "An edge needs _from", "An edge without _from");
    refused([&] { editor.check(routes, std::nullopt, R"({"_from":"saddle","_to":"depots/north"})"); }, "must be a document _id", "A _from without a collection");
    refused([&] { editor.check(routes, std::nullopt, R"({"_from":"barns/one","_to":"depots/north"})"); }, "isn't a collection of cowboy_edits", "A _from into a missing collection");
    refused([&] { editor.check(parcels, changed, *changed.originalShown); }, "No changed values", "An unchanged document");

    // A batch: an edit, inserts of a document and an edge, an edge's new _to and a delete, in one transaction.
    const auto boots = editor.check(parcels, std::nullopt, R"({"_key":"boots","label":"Boots","weight":1.2})");
    const auto anonymous = editor.check(parcels, std::nullopt, R"({"label":"Unnamed"})");
    const auto edge = editor.check(routes, std::nullopt, R"({"_key":"boots-north","_from":"parcels/boots","_to":"depots/north","miles":3})");
    const auto moved = edit(editor, routes, "lasso-south", [](JsonObject* document) { json_object_set_string_member(document, "_to", "depots/north"); });
    const auto spurs = editor.snapshot(parcels, Kind::remove, "spurs", nullptr);
    require(editor.plan(boots).at(0).starts_with("POST /_db/cowboy_edits/_api/document/parcels\n") &&
        editor.plan(spurs).at(0).starts_with("DELETE /_db/cowboy_edits/_api/document/parcels/spurs\nIf-Match: \"" + *spurs.revision + "\""),
        "The insert or delete request was not shown.");
    require(lines(moved) == std::vector<std::string>{"~ _to: \"depots/south\" → \"depots/north\""}, "The edge diff was wrong: " + join(lines(moved)));
    editor.applyAll({changed, boots, anonymous, edge, moved, spurs}, nullptr);
    const auto stored = aql("RETURN [DOCUMENT('parcels/saddle').label, HAS(DOCUMENT('parcels/saddle'), 'note'), DOCUMENT('parcels/saddle').dims.w, "
        "DOCUMENT('parcels/boots').weight, DOCUMENT('routes/lasso-south')._to, DOCUMENT('parcels/spurs'), "
        "LENGTH(FOR p IN parcels FILTER p.label == 'Unnamed' RETURN 1), DOCUMENT('routes/boots-north')._from]");
    require(stored == R"([["Saddle II",false,41,1.2,"depots/north",null,1,"parcels/boots"]])", "The batch was written wrongly: " + stored);

    // A conflict: someone else changes a staged document; the stream transaction aborts and writes nothing.
    reset();
    const auto first = editor.check(parcels, std::nullopt, R"({"_key":"first","label":"First"})");
    const auto lasso = edit(editor, parcels, "lasso", [](JsonObject* document) { json_object_set_string_member(document, "label", "Riata"); });
    aql("UPDATE 'lasso' WITH {label: 'Rope'} IN parcels");
    const auto conflict = fails([&] { editor.applyAll({first, lasso}, nullptr); }, "A batch with a conflict");
    const std::string message = conflict.what();
    require(conflict.written == 0 && message.starts_with("Change 2 (Edit · parcels · lasso) conflicted: the document's _rev changed") &&
        message.ends_with("The transaction was aborted; nothing was written."), "The conflict was unclear: " + message);
    require(aql("RETURN DOCUMENT('parcels/first')") == "[null]", "The aborted transaction wrote its first change.");
    const auto deleted = editor.snapshot(parcels, Kind::remove, "spurs", nullptr);
    aql("REMOVE 'spurs' IN parcels");
    const auto gone = fails([&] { editor.applyAll({deleted}, nullptr); }, "A delete of a deleted document");
    require(std::string_view(gone.what()).find("conflicted: the document was deleted since it was staged") != std::string_view::npos,
        std::string("The deleted document was unclear: ") + gone.what());
    const auto again = editor.check(parcels, std::nullopt, R"({"_key":"saddle"})");
    const auto taken = fails([&] { editor.applyAll({again}, nullptr); }, "A duplicate _key");
    require(std::string_view(taken.what()).find("a document with this _key is already in parcels") != std::string_view::npos,
        std::string("The duplicate _key was unclear: ") + taken.what());

    // The read-only reader is refused.
    reset();
    ArangoDocumentEdits reader(std::make_shared<const ArangoWorkspace>(derive(std::nullopt, "cowboy_edits")));
    const auto readerEdit = edit(reader, reader.inspect("parcels", nullptr), "spurs",
        [](JsonObject* document) { json_object_set_string_member(document, "label", "Nope"); });
    const auto denied = fails([&] { reader.applyAll({readerEdit}, nullptr); }, "The reader's edit");
    require(std::string_view(denied.what()).starts_with("This account can't write to cowboy_edits.") && denied.written == 0,
        std::string("The reader's refusal was unclear: ") + denied.what());
    require(aql("RETURN DOCUMENT('parcels/spurs').label") == R"(["Spurs"])", "The reader wrote.");
    reset();
    return "ArangoDB document edits (one stream transaction, reader refused) passed.";
}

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
            // Indexes, schema rules, query lists and profiles read without a server (README, ArangoDB collections and queries).
            auto objectOf = [](const auto& node) { return json_node_get_object(node.get()); };
            require(ArangoCollections::options(objectOf(tree(R"({"type":"ttl","expireAfter":3600,"estimates":false})"))) == "expires after 3600 s" &&
                ArangoCollections::options(objectOf(tree(R"({"type":"mdi-prefixed","fieldValueTypes":"double","prefixFields":["state"]})"))) == "double values, prefix fields state" &&
                ArangoCollections::options(objectOf(tree(R"({"type":"vector","params":{"metric":"l2","dimension":3,"nLists":2,"defaultNProbe":1},"trainingState":"ready"})"))) ==
                    "metric l2, 3 dimensions, 2 lists, training ready" &&
                ArangoCollections::options(objectOf(tree(R"({"type":"persistent","estimates":false,"storedValues":["code"],"cacheEnabled":true,"deduplicate":true})"))) ==
                    "stores code, cached, no estimates" &&
                ArangoCollections::options(objectOf(tree(R"({"type":"inverted","analyzer":"text_en","storedValues":[],"primarySort":{"fields":[{"field":"created","direction":"asc"}]}})"))) ==
                    "analyzer text_en, sorted by created" &&
                ArangoCollections::options(objectOf(tree(R"({"type":"geo","geoJson":true,"legacyPolygons":false})"))) == "GeoJSON" &&
                ArangoCollections::options(objectOf(tree(R"({"type":"fulltext","minLength":3})"))) == "min length 3",
                "ArangoDB index options were not written out.");
            {
                const auto inverted = ArangoCollections::readIndex("notes", objectOf(tree(
                    R"({"name":"notes_inverted","type":"inverted","fields":[{"name":"title"},{"name":"body"}],"figures":{"indexSize":1171},"sparse":true})")));
                require(inverted.fields == std::vector<std::string>{"title", "body"} && inverted.memory == 1171 && inverted.sparse && !inverted.unique && !inverted.selectivity,
                    "An inverted index was read wrongly.");
                const auto rule = tree(R"({"type":"object","properties":{"weight":{"type":"number","minimum":0},"code":{"type":"string","pattern":"^M[0-9]+$"},"tags":{"type":"array","items":{"type":"string"}}},"required":["code","id"],"additionalProperties":false})");
                const auto figures = tree(R"({"indexes":{"count":1,"size":2048},"cacheInUse":false,"engine":{"documents":53,"indexes":[{"type":"primary","id":0,"count":53}]}})");
                require(ArangoCollections::describe(objectOf(rule)) == std::vector<std::string>{"code (required): string matching ^M[0-9]+$", "tags: array of string",
                        "weight: number, at least 0", "id (required): any value", "No other attributes allowed"} &&
                    ArangoCollections::flatten(figures.get()) == std::vector<std::pair<std::string, std::string>>{{"Indexes", "1"}, {"Index memory", "2.0 KB"},
                        {"Cache in use", "No"}, {"Documents (storage engine)", "53"}, {"Index entries · primary 0", "53"}},
                    "ArangoDB schema rules or collection figures were not read.");
                const auto planNodes = tree(R"([{"type":"SingletonNode","id":1,"dependencies":[],"estimatedCost":1,"estimatedNrItems":1},
                    {"type":"EnumerateCollectionNode","id":2,"dependencies":[1],"collection":"shipments","estimatedCost":55,"estimatedNrItems":53},
                    {"type":"ReturnNode","id":3,"dependencies":[2],"estimatedCost":108,"estimatedNrItems":53}])");
                const auto statsNodes = tree(R"([{"id":1,"calls":1,"items":1,"runtime":0.001},{"id":2,"calls":1,"items":1,"filtered":52,"runtime":0.004},{"id":3,"calls":1,"items":1,"runtime":0.005}])");
                const auto profiled = ArangoWorkspace::profiled(json_node_get_array(planNodes.get()), json_node_get_array(statsNodes.get()));
                require(profiled.size() == 2 && profiled[0].fullScan && profiled[0].items == 1 && profiled[0].filtered == 52 && profiled[1].label == "Return" &&
                    ArangoQueries::stepNote(profiled[0]) == "3.00 ms here (60% of the run) · 1 out, estimated 53 · 1 call · 52 filtered" &&
                    ArangoQueries::stepNote(profiled[1]) == "1.00 ms here (20% of the run) · 1 out, estimated 53 · 1 call",
                    "A profiled AQL plan lost its own times or row counts.");
                ArangoQueries::Reading listed;
                listed.tracking = ArangoQueries::readTracking(objectOf(tree(
                    R"({"enabled":true,"trackSlowQueries":true,"trackBindVars":true,"slowQueryThreshold":1,"slowStreamingQueryThreshold":10,"maxSlowQueries":64,"maxQueryStringLength":4096})")));
                listed.running.push_back(ArangoQueries::readQuery(objectOf(tree(
                    R"json({"id":"9","query":"RETURN SLEEP(@n)","bindVars":{"n":2},"runTime":1.5,"state":"executing","user":"cowboy_reader","started":"2026-01-01T00:00:00Z","stream":false})json")), false));
                const auto listedReport = ArangoQueries::report(listed);
                require(listedReport.sections.at(0).table.rows.at(0).at(5) == R"({"n":2})" && listedReport.sections[0].table.rows[0][3] == "1.5 s" &&
                    std::ranges::any_of(listedReport.facts, [](const auto& f) { return f.name == "Slow query threshold" && f.value == "1 s"; }) &&
                    listedReport.figure && listedReport.sections.at(1).note.find("superuser") != std::string::npos,
                    "ArangoDB running and slow queries were not listed.");
            }
            const auto address = g_getenv("DBCOWBOY_TEST_ARANGO_URI");
            if (!address) throw std::runtime_error("Set DBCOWBOY_TEST_ARANGO_URI to the disposable ArangoDB fixture.");
            const ArangoWorkspace arango(address);
            bool vectorServer = false;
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
                vectorServer = !targets.vectors.empty();
            }
            // Indexes, figures and schema rules: the cowboy_extras database (arango-extras.js) with one index of each kind
            // on parcels (the vector index only with --vector-index) and a JSON Schema rule on manifests.
            {
                std::string extrasAddress = address;
                extrasAddress.replace(extrasAddress.rfind("/cowboy_arango_fixture"), std::string("/cowboy_arango_fixture").size(), "/cowboy_extras");
                const ArangoWorkspace extras(extrasAddress);
                const auto details = extras.collectionDetails(nullptr);
                std::map<std::string, ArangoCollections::Index> parcels;
                std::set<std::string> kinds;
                for (const auto& index : details.indexes) if (index.collection == "parcels") { parcels[index.name] = index; kinds.insert(index.type); }
                std::set<std::string> expected{"fulltext", "geo", "inverted", "mdi", "mdi-prefixed", "persistent", "primary", "ttl"};
                if (vectorServer) expected.insert("vector");
                require(details.collections.size() == 2 && details.collections[0].name == "manifests" && details.collections[1].name == "parcels",
                    "The ArangoDB extras collections were not found.");
                const auto& parcel = details.collections[1];
                const auto& manifest = details.collections[0];
                require(parcel.documents == 12 && !parcel.edge && parcel.indexes == (vectorServer ? 10 : 9) && parcel.indexMemory > 0 && kinds == expected &&
                    parcels.at("expiry").options == "expires after 3600 s" && parcels.at("by_code").unique && parcels.at("by_code").sparse &&
                    parcels.at("by_code").fields == std::vector<std::string>{"code"} && parcels.at("by_state_created").options == "stores code" &&
                    parcels.at("by_state_created").fields == std::vector<std::string>{"state", "created"} && parcels.at("by_state_created").selectivity.value_or(0) > 0 &&
                    parcels.at("grid_by_state").options == "double values, prefix fields state" && parcels.at("grid").options == "double values" &&
                    parcels.at("where").options == "GeoJSON" && parcels.at("note_words").options == "min length 3" &&
                    parcels.at("note_search").options == "analyzer text_en" && parcels.at("note_search").memory.value_or(0) > 0 &&
                    parcels.at("primary").selectivity == 1.0 &&
                    (!vectorServer || parcels.at("parcel_embedding").options == "metric l2, 3 dimensions, 2 lists, training ready") &&
                    std::ranges::find(parcel.figures, std::pair<std::string, std::string>{"Documents (storage engine)", "12"}) != parcel.figures.end() && !parcel.schema,
                    "ArangoDB indexes were read wrongly.");
                const auto collectionsReport = ArangoCollections::report(details);
                require(manifest.schema && manifest.schema->level == "moderate" && manifest.schema->message == "A manifest needs a code like M1 and a weight of at least 0." &&
                    manifest.schema->summary == std::vector<std::string>{"code (required): string matching ^M[0-9]+$", "tags: array of string",
                        "weight: number, at least 0", "No other attributes allowed"} && manifest.schema->rule.find("\"pattern\"") != std::string::npos &&
                    collectionsReport.sections.size() == 4 && collectionsReport.sections[3].title == "Schema rules" && collectionsReport.sections[3].table.rows.size() == 1 &&
                    collectionsReport.figure && std::ranges::any_of(collectionsReport.facts, [](const auto& f) { return f.name == "Schema rules" && f.value == "1"; }),
                    "ArangoDB schema rules were read wrongly.");
                // Running and slow queries: a sleeping read on a second connection shows while it runs, then in the slow list
                // (arango-extras.js lowers the slow threshold to 1 second). The app only reads these lists.
                const std::string sleepy = "FOR p IN parcels FILTER p.state == @state LIMIT 1 RETURN SLEEP(1.5)";
                auto sleeping = std::async(std::launch::async, [extrasAddress, sleepy] {
                    return ArangoWorkspace(extrasAddress).runAql(sleepy, R"({"state":"held"})", nullptr).rows.size();
                });
                ArangoQueries::Reading during;
                const auto seen = [&] { return std::ranges::any_of(during.running, [&](const auto& q) { return q.aql == sleepy; }); };
                for (int attempt = 0; attempt < 12 && !seen(); ++attempt) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    during = extras.queries(nullptr);
                }
                require(sleeping.get() == 1, "The sleeping query didn't finish.");
                const auto after = extras.queries(nullptr);
                require(during.tracking && during.tracking->enabled && during.tracking->slowThreshold == 1 && during.tracking->trackBindVars && during.notes.empty() &&
                    std::ranges::any_of(during.running, [&](const auto& q) {
                        return q.aql == sleepy && q.user == "cowboy_reader" && q.state == "executing" && !q.slow && q.bindVars.find("\"held\"") != std::string::npos; }) &&
                    std::ranges::any_of(after.slow, [&](const auto& q) {
                        return q.aql == sleepy && q.state == "finished" && q.slow && q.seconds >= 1.4 && q.bindVars.find("\"held\"") != std::string::npos; }) &&
                    std::ranges::none_of(after.running, [&](const auto& q) { return q.aql == sleepy; }) && !ArangoQueries::report(after).sections.at(1).table.rows.empty(),
                    "ArangoDB running or slow queries were missed.");
            }
            // Profile: the same read-only check as Run, then each step's rows, calls and own time on the drawn plan.
            {
                const auto profile = arango.profileAql("FOR s IN shipments FILTER s.state == @state RETURN s._key", R"({"state":"received"})", nullptr);
                double shares = 0;
                for (const auto& step : profile.steps) shares += step.share;
                require(profile.rows == 1 && !profile.more && profile.scannedFull == 53 && profile.seconds > 0 &&
                    std::ranges::any_of(profile.phases, [](const auto& p) { return p.first == "executing"; }) &&
                    std::ranges::any_of(profile.steps, [](const auto& s) { return s.fullScan && s.detail == "shipments" && s.items == 1 && s.filtered == 52 && s.calls >= 1; }) &&
                    !profile.steps.empty() && profile.steps.back().label == "Return" && profile.steps.back().items == 1 &&
                    std::ranges::all_of(profile.steps, [](const auto& s) { return s.seconds >= 0 && s.share >= 0 && s.share <= 1; }) && shares >= 0.5 && shares <= 1.0001 &&
                    ArangoQueries::summary(profile).front().starts_with("Ran in "), "The ArangoDB profile was read wrongly.");
                bool refused = false;
                try { (void)arango.profileAql("FOR s IN shipments REMOVE s IN shipments", "", nullptr); }
                catch (const std::invalid_argument& error) { refused = std::string_view(error.what()).find("changes data") != std::string_view::npos; }
                require(refused, "A writing AQL query was profiled.");
            }
            std::cout << "ArangoDB collection discovery, documents, typed filters, named graphs, AQL, server status, the graph explorer, services, search, "
                         "indexes, collection figures, schema rules, running and slow queries and profiles passed.\n";
            // Reviewed document edits (DBCOWBOY_TEST_EDITS=1) on cowboy_edits, through the writer and the read-only reader.
            if (g_strcmp0(g_getenv("DBCOWBOY_TEST_EDITS"), "1") == 0) std::cout << arangoDocumentEditChecks(address) << "\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
}
