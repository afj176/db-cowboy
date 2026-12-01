// `dbcowboy --check-mongo`. Included inside main.cpp's anonymous namespace.
int runMongoCheck() {
        try {
            auto address = g_getenv("DBCOWBOY_TEST_MONGO_URI");
            if (!address) throw std::runtime_error("Set DBCOWBOY_TEST_MONGO_URI to the disposable MongoDB fixture.");
            MongoWorkspace mongo(address, "cowboy_mongo_fixture");
            const auto sources = mongo.refreshCollections();
            const auto shipment = std::ranges::find(sources, "shipments", &MongoWorkspace::Source::name);
            const auto view = std::ranges::find(sources, "shipment_summary", &MongoWorkspace::Source::name);
            if (shipment == sources.end() || shipment->view || view == sources.end() || !view->view)
                throw std::runtime_error("MongoDB discovery did not distinguish collections and views.");
            const std::string credentials = "cowboy_reader:cowboy-mongo-fixture@";
            std::string scoped(address);
            const auto account = scoped.find(credentials);
            if (account == std::string::npos) throw std::runtime_error("Set the MongoDB fixture reader URI.");
            scoped.replace(account, credentials.size(), "cowboy_view_only:cowboy-view-fixture@");
            MongoWorkspace viewReader(scoped, "cowboy_mongo_fixture");
            const auto visible = viewReader.refreshCollections();
            const auto summarized = viewReader.read("shipment_summary", "{}", false);
            if (visible.size() != 1 || !visible.front().view || visible.front().name != "shipment_summary" ||
                summarized.documents.size() != 1 || summarized.documents.front().json.find("received") == std::string::npos)
                throw std::runtime_error("The find-only fixture role could not discover or browse its MongoDB view.");
            const auto indexes = mongo.indexes("shipments");
            const auto compound = std::ranges::find(indexes.documents, "shipment_state_reference", &MongoWorkspace::Document::title);
            if (indexes.limited || indexes.documents.size() != 2 || compound == indexes.documents.end())
                throw std::runtime_error("MongoDB did not return the fixture indexes.");
            const auto definition = MongoWorkspace::inspect(compound->json);
            const auto keys = std::ranges::find(definition, "key", &MongoWorkspace::ViewField::name);
            const auto hidden = std::ranges::find(definition, "hidden", &MongoWorkspace::ViewField::name);
            const auto partial = std::ranges::find(definition, "partialFilterExpression", &MongoWorkspace::ViewField::name);
            if (keys == definition.end() || keys->children.size() != 2 || keys->children[0].name != "state" ||
                keys->children[1].name != "reference" || keys->children[1].value.find("-1") == std::string::npos ||
                hidden == definition.end() || hidden->value != "true" || partial == definition.end() ||
                partial->children.empty() || partial->children.front().name != "reference")
                throw std::runtime_error("MongoDB did not preserve index key order, direction or options.");
            const auto validation = mongo.validation("shipments");
            if (validation.limited || validation.documents.size() != 1 || !mongo.validation("archive").documents.empty())
                throw std::runtime_error("MongoDB did not distinguish configured validation from unrelated settings.");
            const auto settings = MongoWorkspace::inspect(validation.documents.front().json);
            const auto rule = std::ranges::find(settings, "validator", &MongoWorkspace::ViewField::name);
            const auto level = std::ranges::find(settings, "validationLevel", &MongoWorkspace::ViewField::name);
            const auto action = std::ranges::find(settings, "validationAction", &MongoWorkspace::ViewField::name);
            if (settings.size() != 3 || rule == settings.end() || rule->children.size() != 1 ||
                rule->children.front().name != "$jsonSchema" || level == settings.end() || level->value != R"("moderate")" ||
                action == settings.end() || action->value != R"("warn")")
                throw std::runtime_error("MongoDB did not preserve schema rules and enforcement settings.");
            using Order = MongoWorkspace::DocumentOrder;
            std::unique_ptr<GCancellable, decltype(&g_object_unref)> cancelled(g_cancellable_new(), g_object_unref);
            g_cancellable_cancel(cancelled.get());
            try {
                (void)mongo.read("archive", R"({"eligible":true})", false, {}, Order::ascending, 0, cancelled.get());
                throw std::logic_error("A cancelled MongoDB read returned documents.");
            } catch (const std::runtime_error& error) {
                if (std::string_view(error.what()) != "MongoDB operation stopped.") throw;
            }
            const auto ascending = mongo.read("archive", R"({"eligible":true})", false, {}, Order::ascending);
            const auto descending = mongo.read("archive", R"({"eligible":true})", false, {}, Order::descending);
            if (!ascending.limited || ascending.documents.size() != 50 || ascending.documents.front().title != R"("001")" ||
                ascending.documents.back().title != R"("050")" || !descending.limited || descending.documents.size() != 50 ||
                descending.documents.front().title != R"("051")" || descending.documents.back().title != R"("002")")
                throw std::runtime_error("MongoDB should filter and sort on the server before taking the document preview.");
            const auto ascendingTail = mongo.read("archive", R"({"eligible":true})", false, {}, Order::ascending, ascending.documents.size());
            const auto descendingTail = mongo.read("archive", R"({"eligible":true})", false, {}, Order::descending, descending.documents.size());
            if (ascendingTail.limited || ascendingTail.documents.size() != 1 || ascendingTail.documents.front().title != R"("051")" ||
                descendingTail.limited || descendingTail.documents.size() != 1 || descendingTail.documents.front().title != R"("001")")
                throw std::runtime_error("Sorted MongoDB pages lost the last matching document.");
            int32_t byteOffset = 0;
            for (int expected = 1; expected <= 3; ++expected) {
                const auto page = mongo.read("archive", R"({"preview_bytes":true})", false, {}, Order::ascending, byteOffset);
                if (page.documents.size() != 1 || page.documents.front().title != "\"byte-" + std::to_string(expected) + "\"" ||
                    page.limited != (expected < 3))
                    throw std::runtime_error("MongoDB paging must advance by the number of documents displayed when the byte budget is reached.");
                byteOffset += static_cast<int32_t>(page.documents.size());
            }
            const auto found = mongo.read("shipments", R"({"_id":{"$oid":"64f000000000000000000001"}})", false);
            if (found.documents.size() != 1 || found.limited)
                throw std::runtime_error("MongoDB did not return the requested ObjectId.");
            auto fields = MongoWorkspace::inspect(found.documents.front().json);
            auto has = [&](std::string_view name, std::string_view type) {
                return std::ranges::any_of(fields, [&](const auto& field) { return field.name == name && field.type == type; });
            };
            if (!has("_id", "ObjectId") || !has("cost", "Decimal128") || !has("received", "Date") || !has("details", "Document"))
                throw std::runtime_error("MongoDB lost BSON types in the inspector.");
            const auto groups = mongo.read("shipments", R"([{"$group":{"_id":"$state","count":{"$sum":1}}},{"$sort":{"_id":1}}])", true);
            if (groups.documents.size() != 2 || groups.documents[0].json.find("51") == std::string::npos)
                throw std::runtime_error("MongoDB aggregation returned unexpected groups.");
            constexpr auto pipeline = R"([{"$match":{"state":"received"}},{"$project":{"details":0}}])";
            const auto initial = mongo.read("shipments", pipeline, true, MongoWorkspace::StagePreview{1, false});
            const auto input = mongo.read("shipments", pipeline, true, MongoWorkspace::StagePreview{2, false});
            const auto output = mongo.read("shipments", pipeline, true, MongoWorkspace::StagePreview{2, true});
            if (!initial.limited || initial.documents.size() != 50 || input.documents.size() != 1 || output.documents.size() != 1 ||
                input.documents.front().json.find("\"details\"") == std::string::npos ||
                output.documents.front().json.find("\"details\"") != std::string::npos)
                throw std::runtime_error("MongoDB stage previews returned the wrong input, output, or window size.");
            const auto preview = mongo.read("shipments", "{}", false);
            if (!preview.limited || preview.documents.size() != 50)
                throw std::runtime_error("MongoDB preview did not honor its document limit.");
            auto rejects = [&](const char* text, bool aggregate, std::optional<MongoWorkspace::StagePreview> stage = {}) {
                try { mongo.read("shipments", text, aggregate, stage); }
                catch (const std::invalid_argument&) { return; }
                throw std::runtime_error("MongoDB accepted an unsupported write or JavaScript query.");
            };
            rejects(R"({"$where":"return true"})", false);
            rejects(R"([{"$out":"target"}])", true);
            rejects(R"([{"$facet":{"nested":[{"$merge":"target"}]}}])", true);
            rejects(R"([{"$match":{}},{"$out":"target"}])", true, MongoWorkspace::StagePreview{1, true});
            rejects(R"([{"$match":{}}])", true, MongoWorkspace::StagePreview{2, false});
            // Server status: hello and buildInfo work for any account; serverStatus needs clusterMonitor, which the reader lacks.
            auto hasFact = [](const ServerOverview& overview, const char* name) { return std::ranges::any_of(overview.facts, [&](const auto& fact) { return fact.name == name && !fact.value.empty(); }); };
            const auto status = mongo.serverStatus(nullptr);
            if (!hasFact(status, "Version") || !hasFact(status, "Role") || status.note.empty() ||
                std::ranges::none_of(status.facts, [](const auto& fact) { return fact.name == "Server status" && fact.value.find("clusterMonitor") != std::string::npos; }))
                throw std::runtime_error("MongoDB server status failed.");
            // Schema map: a $sample of the whole shipments collection keeps every BSON type and nested path.
            const auto [sampled, estimated] = mongo.sample("shipments", 1000);
            const auto shape = MongoSchema::analyze(sampled);
            auto path = [&](const char* name) -> const MongoSchema::Field& {
                const auto found = std::ranges::find(shape.fields, std::string(name), &MongoSchema::Field::path);
                if (found == shape.fields.end()) throw std::runtime_error(std::string("The MongoDB schema missed ") + name + ".");
                return *found;
            };
            const auto onlyType = [](const MongoSchema::Field& field, const char* type) { return field.types.size() == 1 && field.types.contains(type); };
            if (sampled.size() != 52 || estimated != 52 || shape.sampled != 52 || shape.fields.front().path != "_id" ||
                path("_id").present != 52 || !onlyType(path("_id"), "objectId") || path("state").present != 52 ||
                path("state").distinct != std::set<std::string>{"pending", "received"} || !onlyType(path("cost"), "decimal") ||
                !onlyType(path("received"), "date") || path("received").examples != std::vector<std::string>{"2025-01-15 00:00:00Z"} ||
                !onlyType(path("details"), "object") || !onlyType(path("details.notes"), "array") || path("reference").present != 51 ||
                MongoSchema::filterFor(path("reference")) != R"({ "reference": { "$exists": true } })")
                throw std::runtime_error("The MongoDB schema sample was wrong.");
            const auto schemaReport = MongoSchema::report("shipments", shape, estimated);
            if (!schemaReport.figure || std::ranges::none_of(schemaReport.figure->marks, [](const auto& mark) { return mark.key == "details.notes"; }) ||
                schemaReport.sections.at(0).table.rows.size() != shape.fields.size() || !schemaReport.sections.at(1).table.rows.empty())
                throw std::runtime_error("The MongoDB schema report was incomplete.");
            // Mixed types: the rarest type is what a click filters on; arrays of documents contribute their fields.
            const auto mixed = MongoSchema::analyze({R"({"price":"12.50","tags":[{"name":"a"},{"name":{"$numberInt":"1"}}]})",
                R"({"price":{"$numberDouble":"3.5"}})", R"({"price":{"$numberDouble":"4.0"}})", R"({"price":null})"});
            const auto price = std::ranges::find(mixed.fields, std::string("price"), &MongoSchema::Field::path);
            const auto tags = std::ranges::find(mixed.fields, std::string("tags.name"), &MongoSchema::Field::path);
            if (price == mixed.fields.end() || price->present != 4 || price->types.at("double") != 2 || price->types.at("string") != 1 ||
                price->types.at("null") != 1 || MongoSchema::filterFor(*price) != R"({ "price": { "$type": "string" } })" ||
                tags == mixed.fields.end() || tags->types.size() != 2 || MongoSchema::report("mixed", mixed, 4).sections.at(1).table.rows.size() != 2)
                throw std::runtime_error("MongoDB mixed-type analysis failed.");
            // Search: the fixture server has no mongot, so the view says what search needs instead of failing.
            auto require = [](bool condition, const std::string& error) { if (!condition) throw std::runtime_error(error); };
            const auto noSearch = mongo.searchIndexes("shipments");
            require(noSearch.note == MongoSearch::unavailable && noSearch.indexes.empty() &&
                MongoSearch::report(noSearch, nullptr, "").caption.find("mongot") != std::string::npos,
                "A MongoDB server without search was reported wrongly: " + noSearch.note);
            try { (void)mongo.searchIndexes("shipment_summary"); throw std::logic_error("A view listed search indexes."); }
            catch (const std::invalid_argument&) {}
            // With a search-capable server (MongoDB Atlas local: mongod and mongot), the fixture's cargo collection is searched for real.
            if (const auto searchUri = g_getenv("DBCOWBOY_MONGO_SEARCH_URI"); searchUri && *searchUri) {
                MongoWorkspace searching(searchUri, "cowboy_search");
                const auto reading = searching.searchIndexes("cargo");
                require(reading.note.empty() && reading.indexes.size() == 2 &&
                    std::ranges::all_of(reading.indexes, [](const auto& i) { return i.queryable && i.status == "READY"; }) &&
                    reading.indexes[0].name == "cargo_text" && reading.indexes[0].type == "search" && reading.indexes[0].vectors.empty() &&
                    reading.indexes[1].name == "cargo_vectors" && reading.indexes[1].type == "vectorSearch" && reading.indexes[1].vectors.size() == 1 &&
                    reading.indexes[1].vectors[0].path == "embedding" && reading.indexes[1].vectors[0].dimensions == 3 && reading.indexes[1].vectors[0].similarity == "cosine",
                    "MongoDB search indexes were read wrongly.");
                const auto words = searching.search("cargo", reading.indexes[0], "cold", 10);
                const auto near = searching.search("cargo", reading.indexes[1], "[0, 1, 0]", 3);
                const auto nearReport = MongoSearch::report(reading, &near, "");
                std::vector<std::string> nearLabels;
                for (const auto& hit : near.hits) nearLabels.push_back(hit.label);
                require(words.kind == "Text" && words.measure == "searchScore" && words.hits.size() == 2 &&
                    std::ranges::all_of(words.hits, [](const auto& h) { return h.score > 0 && (h.label == "north" || h.label == "northeast"); }) &&
                    near.kind == "Vector" && !near.lowerIsCloser && nearLabels == std::vector<std::string>{"east", "northeast", "north"} &&
                    std::ranges::all_of(near.hits, [](const auto& h) {
                        return std::ranges::none_of(h.fields, [](const auto& f) { return f.first == "embedding"; }) &&
                            std::ranges::any_of(h.fields, [](const auto& f) { return f.first == "title"; });
                    }) && near.hits[0].score > near.hits[2].score &&
                    nearReport.sections.at(0).table.rows.size() == 3 && nearReport.sections.at(1).table.rows.size() == 2,
                    "MongoDB search was wrong.");
                for (const auto& [which, text] : std::initializer_list<std::pair<size_t, const char*>>{{1, "[1, 0]"}, {1, "cold"}, {0, "[1, 0, 0]"}}) {
                    try { (void)searching.search("cargo", reading.indexes[which], text, 3); throw std::logic_error(std::string("MongoDB accepted a mismatched search: ") + text); }
                    catch (const std::invalid_argument&) {}
                }
                std::cout << "MongoDB Atlas Search and Vector Search checks passed.\n";
            }
            // Extras (README, MongoDB views): change events, the validation form, GridFS detection and the time series chart
            // from fixed input, then time series, validation, GridFS, index health and change streams on cowboy_extras.
            auto parsed = [](const char* json) {
                std::unique_ptr<bson_t, decltype(&bson_destroy)> document(bson_new_from_json(reinterpret_cast<const uint8_t*>(json), -1, nullptr), bson_destroy);
                if (!document) throw std::logic_error(std::string("Bad check JSON: ") + json);
                return MongoValue::document(document.get());
            };
            const auto updateEvent = MongoChanges::read(parsed(R"({"operationType":"update","documentKey":{"_id":"c1"},"wallTime":{"$date":"2025-01-01T00:00:05Z"},"updateDescription":{"updatedFields":{"qty":2,"status":"packed"},"removedFields":["note"]}})"));
            const auto insertEvent = MongoChanges::read(parsed(R"({"operationType":"insert","documentKey":{"_id":{"$oid":"64f000000000000000000009"}},"fullDocument":{"_id":{"$oid":"64f000000000000000000009"},"qty":1,"note":"x"}})"));
            require(updateEvent.operation == "update" && updateEvent.key == "c1" && updateEvent.changed == "qty, status; removed note" &&
                updateEvent.time && MongoText::time(*updateEvent.time) == "2025-01-01 00:00:05Z" && insertEvent.operation == "insert" &&
                insertEvent.key == "64f000000000000000000009" && insertEvent.changed == "qty, note" && !insertEvent.time,
                "MongoDB change events were read wrongly: " + updateEvent.changed + " / " + insertEvent.changed);
            std::vector<MongoChanges::Event> keptEvents;
            std::vector<MongoChanges::Event> many;
            for (int i = 0; i < 250; ++i) many.push_back({"insert", std::to_string(i), std::nullopt, ""});
            MongoChanges::keep(keptEvents, many);
            const auto keptReport = MongoChanges::report("dispatch", keptEvents, "Watching", std::nullopt, "");
            require(keptEvents.size() == MongoChanges::kept && keptEvents.front().key == "249" && keptEvents.back().key == "50" &&
                std::ranges::any_of(keptReport.facts, [](const auto& f) { return f.name == "Events shown" && f.value.find("newest 200") != std::string::npos; }),
                "The MongoDB change stream must keep the newest 200 events, newest first.");
            const auto standaloneReport = MongoChanges::report("dispatch", {}, "Needs a replica set", std::nullopt, MongoChanges::needsReplicaSet);
            require(!standaloneReport.figure && standaloneReport.caption == MongoChanges::needsReplicaSet && MongoChanges::standalone(40573, ""),
                "A standalone server's change stream report must say what it needs.");
            const auto form = MongoValidation::fields(parsed(R"({"bsonType":"object","required":["a"],"properties":{"a":{"bsonType":["int","long"],"minimum":1,"description":"Count"},"b":{"enum":["x",2]},"c":{"bsonType":"object","additionalProperties":false,"properties":{"d":{"bsonType":"string","pattern":"^z"}}},"e":{"bsonType":"array","items":{"bsonType":"object","required":["f"],"properties":{"f":{"type":"number","exclusiveMaximum":true,"maximum":9.5}}}}}})"));
            std::vector<std::string> formFields;
            for (const auto& rule : form) formFields.push_back(rule.field);
            require(formFields == std::vector<std::string>{"a", "b", "c", "c.d", "e", "e[]", "e[].f"} && form[0].required && form[0].type == "int, long" &&
                form[0].rules == "minimum 1" && form[0].description == "Count" && form[1].type == "enum" && form[1].rules == "one of x, 2" &&
                form[2].rules == "no other fields" && form[3].rules == "pattern ^z" && form[6].required && form[6].type == "number" &&
                form[6].rules == "maximum 9.5 · exclusiveMaximum true", "The MongoDB validation form was wrong: " + form[6].rules);
            const auto operatorsOnly = MongoValidation::report({"c", parsed(R"({"qty":{"$gte":0}})"), "", ""});
            require(std::ranges::any_of(operatorsOnly.facts, [](const auto& f) { return f.name == "Rules from" && f.value == "Query operators"; }) &&
                std::ranges::any_of(operatorsOnly.sections, [](const auto& s) { return s.title == "Query operators" && s.table.rows.size() == 1; }) &&
                operatorsOnly.sections.back().title == "Raw" &&
                std::ranges::any_of(MongoValidation::report({"c", std::nullopt, "", ""}).facts, [](const auto& f) { return f.name == "Validator" && f.value == "None"; }),
                "A MongoDB validator without $jsonSchema, or no validator, was described wrongly.");
            require(MongoGridFs::buckets(std::vector<std::string>{"fs.files", "fs.chunks", "lonely.files", "docs.chunks"}) == std::vector<std::string>{"fs"} &&
                MongoGridFs::kind(std::string_view("\x89PNG\r\n\x1a\n\0", 9), false) == "png" && MongoGridFs::kind("\xFF\xD8\xFF\xE0", false) == "jpeg" &&
                MongoGridFs::kind("GIF89a..", false) == "gif" && MongoGridFs::kind(std::string_view("RIFF\0\0\0\0WEBPVP8 ", 16), false) == "webp" &&
                MongoGridFs::kind("plain text", false) == "text" && MongoGridFs::kind(std::string_view("a\0b", 3), false) == "binary" &&
                MongoGridFs::kind("a\xC3", true) == "text" && MongoGridFs::kind("a\xC3", false) == "binary",
                "GridFS bucket or preview detection failed.");
            std::vector<MongoTimeSeries::Point> chartPoints;
            for (int i = 0; i < 4; ++i)
                for (const char* s : {"a", "b"})
                    chartPoints.push_back({1735689600000LL + i * 300000LL, s, {{"v", i + (std::string(s) == "b" ? 10.0 : 0.0)}}});
            const auto chart = MongoTimeSeries::chart(chartPoints, "v");
            auto marksWhere = [&](auto test) { return std::ranges::count_if(chart.marks, test); };
            require(marksWhere([](const auto& m) { return m.kind == "Dot"; }) == 8 &&
                marksWhere([](const auto& m) { return m.kind == "Line" && m.role.starts_with("series:"); }) == 6 &&
                marksWhere([](const auto& m) { return m.tip == "b · 2025-01-01 00:15:00Z · v 13"; }) == 1 &&
                marksWhere([](const auto& m) { return m.text == "00:15"; }) == 1 && marksWhere([](const auto& m) { return m.text == "13"; }) == 1 &&
                MongoText::duration(86400) == "1 day" && MongoText::duration(90) == "90 seconds" && MongoText::number(12.50) == "12.5",
                "The MongoDB time series chart was drawn wrongly.");
            MongoWorkspace extras(address, "cowboy_extras");
            const auto series = MongoTimeSeries::load(extras, "readings", "temp");
            const auto seriesReport = MongoTimeSeries::report(series);
            std::set<std::string> seriesNames;
            for (const auto& point : series.points) seriesNames.insert(point.series);
            auto measures = series.measures;
            std::ranges::sort(measures);
            require(series.current && series.current->timeField == "ts" && series.current->metaField == "sensor" && series.current->granularity == "minutes" &&
                series.current->bucketMaxSpanSeconds == 86400 && series.points.size() == 36 && measures == std::vector<std::string>{"humidity", "temp"} &&
                series.measure == "temp" && seriesNames == std::set<std::string>{"east", "north", "south"} && series.points.front().time < series.points.back().time &&
                seriesReport.figure && std::ranges::count_if(seriesReport.figure->marks, [](const auto& m) { return m.kind == "Dot"; }) == 36 &&
                std::ranges::any_of(seriesReport.figure->marks, [](const auto& m) { return m.tip == "north · 2025-01-01 00:55:00Z · temp 25.5"; }) &&
                std::ranges::any_of(seriesReport.facts, [](const auto& f) { return f.name == "Bucket span" && f.value == "1 day"; }) &&
                seriesReport.sections.at(0).table.rows.size() == 36, "The MongoDB time series reading was wrong.");
            const auto humidity = MongoTimeSeries::load(extras, "readings", "humidity");
            const auto notSeries = MongoTimeSeries::load(extras, "crates", "");
            require(humidity.measure == "humidity" && !notSeries.current && notSeries.all.size() == 1 && notSeries.all.front().name == "readings" &&
                !MongoTimeSeries::report(notSeries).figure && MongoTimeSeries::load(mongo, "shipments", "").all.empty(), "MongoDB time series detection failed.");
            const auto rules = MongoValidation::load(extras, "crates");
            const auto rulesReport = MongoValidation::report(rules);
            std::vector<std::string> ruleRows;
            for (const auto& row : rulesReport.sections.at(0).table.rows) ruleRows.push_back(row[0] + "|" + row[1] + "|" + row[2] + "|" + row[3] + "|" + row[4]);
            require(rules.level == "strict" && rules.action == "error" && ruleRows == std::vector<std::string>{
                    "sku|Yes|string|pattern ^CR-[0-9]{4}$|Crate code", "weight|Yes|double, int|minimum 0 · maximum 500|", "status||enum|one of packed, shipped, returned|",
                    "dims||object||", "dims.w|Yes|int|minimum 1|", "dims.h||int||", "tags||array|maxItems 5|", "tags[]||string|minLength 2|"} &&
                std::ranges::any_of(rulesReport.facts, [](const auto& f) { return f.name == "Required fields" && f.value == "sku, weight"; }) &&
                rulesReport.sections.back().table.rows.size() > 10 &&
                std::ranges::any_of(MongoValidation::report(MongoValidation::load(mongo, "shipments")).facts, [](const auto& f) { return f.name == "Validation action" && f.value == "warn"; }) &&
                !MongoValidation::load(mongo, "archive").validator, "The MongoDB validation form was wrong: " + (ruleRows.empty() ? "" : ruleRows[1]));
            require(MongoGridFs::buckets(extras) == std::vector<std::string>{"manifests"} && MongoGridFs::buckets(mongo).empty(), "GridFS buckets were found wrongly.");
            const auto files = MongoGridFs::files(extras, "manifests");
            std::vector<std::string> fileNames;
            for (const auto& file : files) fileNames.push_back(file.name);
            require(fileNames == std::vector<std::string>{"long.log", "blob.bin", "pixel.png", "notes.txt"} && files[3].contentType == "text/plain" &&
                files[3].chunkSize == 32 && files[3].chunks() == 3 && files[2].contentType == "image/png" && files[0].length == 70000,
                "GridFS files were listed wrongly.");
            const auto notes = MongoGridFs::preview(extras, "manifests", files[3]);
            const auto pixel = MongoGridFs::preview(extras, "manifests", files[2]);
            const auto blob = MongoGridFs::preview(extras, "manifests", files[1]);
            const auto log = MongoGridFs::preview(extras, "manifests", files[0]);
            const auto notesReport = MongoGridFs::report("manifests", MongoGridFs::buckets(extras), files, &files[3], &notes);
            const auto blobReport = MongoGridFs::report("manifests", MongoGridFs::buckets(extras), files, &files[1], &blob);
            require(notes.kind == "text" && !notes.truncated && notes.bytes.starts_with("Crate manifest\nCR-0001") && static_cast<long long>(notes.bytes.size()) == files[3].length &&
                pixel.kind == "png" && !pixel.truncated && static_cast<long long>(pixel.bytes.size()) == files[2].length && blob.kind == "binary" && blob.bytes.size() == 16 &&
                log.kind == "text" && log.truncated && log.bytes.size() == MongoGridFs::textBytes &&
                notesReport.sections.at(0).title == "Preview" && notesReport.sections.at(0).table.rows.size() == 5 &&
                std::ranges::any_of(notesReport.figure->marks, [](const auto& m) { return m.key == "3"; }) &&
                blobReport.sections.at(0).table.rows.at(0).at(1) == "00 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f",
                "GridFS previews were wrong: " + notes.kind + " " + pixel.kind + " " + blob.kind + " " + log.kind);
            // Index health: the read below uses by_city; nothing uses by_zip. The main fixture's reader lacks indexStats.
            (void)extras.read("stops", R"({"city":"Leeds"})", false);
            const auto health = MongoIndexHealth::load(extras, "stops");
            const auto healthReport = MongoIndexHealth::report(health);
            auto indexNamed = [&](const char* name) -> const MongoIndexHealth::Index& {
                const auto found = std::ranges::find(health.indexes, std::string(name), &MongoIndexHealth::Index::name);
                if (found == health.indexes.end()) throw std::runtime_error(std::string("Index health missed ") + name + ".");
                return *found;
            };
            require(health.usageNote.empty() && health.sizeNote.empty() && health.totalSize.value_or(0) > 0 && health.indexes.size() == 3 &&
                indexNamed("by_city").uses.value_or(0) >= 1 && indexNamed("by_zip").uses == 0 && indexNamed("by_zip").size.value_or(0) > 0 &&
                indexNamed("by_zip").since && indexNamed("by_city").keys == R"({ "city" : 1 })" &&
                std::ranges::any_of(healthReport.facts, [](const auto& f) { return f.name == "Unused" && f.value == "by_zip"; }) &&
                std::ranges::any_of(healthReport.figure->marks, [](const auto& m) { return m.role == "warn" && m.key == "by_zip"; }),
                "MongoDB index health was wrong: " + indexNamed("by_city").keys);
            const auto limited = MongoIndexHealth::load(mongo, "shipments");
            const auto limitedReport = MongoIndexHealth::report(limited);
            require(limited.usageNote == MongoIndexHealth::usageNeedsPrivilege && std::ranges::all_of(limited.indexes, [](const auto& i) { return i.size.value_or(0) > 0; }) &&
                std::ranges::any_of(limitedReport.facts, [](const auto& f) { return f.name == "Index usage"; }) &&
                std::ranges::none_of(limitedReport.facts, [](const auto& f) { return f.name == "Unused"; }),
                "MongoDB index health must say what index usage needs when the account can't read it.");
            // Change streams: a standalone server says it needs a replica set.
            const auto standaloneNote = MongoChanges::note(extras);
            if (!standaloneNote.empty()) {
                try { MongoChanges::Stream refused(address, "cowboy_extras", "dispatch"); throw std::logic_error("A standalone MongoDB server opened a change stream."); }
                catch (const std::invalid_argument& error) { require(error.what() == MongoChanges::needsReplicaSet, std::string("The change stream refusal was unclear: ") + error.what()); }
            }
            std::cout << "MongoDB time series, validation form, GridFS and index health checks passed" << (standaloneNote.empty() ? "." : " (change streams need a replica set here).") << "\n";
            // On a replica set (Atlas local), the check writes through its own client and the view sees each change.
            if (const auto replicaUri = g_getenv("DBCOWBOY_MONGO_SEARCH_URI"); replicaUri && *replicaUri) {
                MongoWorkspace watching(replicaUri, "cowboy_extras");
                require(MongoChanges::note(watching).empty(), "A replica set member must offer change streams.");
                MongoChanges::Stream stream(replicaUri, "cowboy_extras", "dispatch");
                std::string writerUri(replicaUri);
                if (const auto scheme = writerUri.find("//"), at = writerUri.find('@'); scheme != std::string::npos && at != std::string::npos && at > scheme)
                    writerUri.erase(scheme + 2, at - scheme - 1);
                std::unique_ptr<mongoc_client_t, decltype(&mongoc_client_destroy)> writer(mongoc_client_new(writerUri.c_str()), mongoc_client_destroy);
                require(writer != nullptr, "The change stream check could not connect its writer.");
                std::unique_ptr<mongoc_collection_t, decltype(&mongoc_collection_destroy)> dispatch(mongoc_client_get_collection(writer.get(), "cowboy_extras", "dispatch"), mongoc_collection_destroy);
                const auto id = "check-" + std::to_string(g_get_real_time());
                auto bsonOf = [](const std::string& json) {
                    return std::unique_ptr<bson_t, decltype(&bson_destroy)>(bson_new_from_json(reinterpret_cast<const uint8_t*>(json.c_str()), -1, nullptr), bson_destroy);
                };
                const auto selector = bsonOf("{\"_id\": \"" + id + "\"}");
                bson_error_t writeError{};
                require(mongoc_collection_insert_one(dispatch.get(), bsonOf("{\"_id\": \"" + id + "\", \"qty\": 1, \"note\": \"x\"}").get(), nullptr, nullptr, &writeError) &&
                    mongoc_collection_update_one(dispatch.get(), selector.get(), bsonOf(R"({"$set": {"qty": 2, "status": "packed"}, "$unset": {"note": ""}})").get(), nullptr, nullptr, &writeError) &&
                    mongoc_collection_delete_one(dispatch.get(), selector.get(), nullptr, nullptr, &writeError),
                    std::string("The change stream check could not write: ") + writeError.message);
                std::vector<MongoChanges::Event> seen;
                auto mine = [&] { std::vector<MongoChanges::Event> found; for (const auto& e : seen) if (e.key == id) found.push_back(e); return found; };
                for (int attempt = 0; attempt < 15 && mine().size() < 3; ++attempt) MongoChanges::keep(seen, stream.next());
                const auto events = mine();
                require(events.size() == 3 && events[0].operation == "delete" && events[1].operation == "update" && events[2].operation == "insert" &&
                    events[1].changed == "qty, status; removed note" && events[2].changed == "qty, note" &&
                    std::ranges::all_of(events, [](const auto& e) { return e.time.has_value(); }) &&
                    MongoChanges::report("dispatch", seen, "Watching", std::nullopt, "").sections.at(0).table.rows.size() == seen.size(),
                    "The MongoDB change stream was wrong.");
                std::cout << "MongoDB change stream checks passed.\n";
            }
            std::cout << "MongoDB discovery, BSON inspection, filtering, aggregation, indexes, validation, server status, schema sampling and search passed.\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
}
