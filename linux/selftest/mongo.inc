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
            std::cout << "MongoDB discovery, BSON inspection, filtering, aggregation, indexes, validation, server status and schema sampling passed.\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
}
