// `dbcowboy --check-redis`. Included inside main.cpp's anonymous namespace.
int runRedisCheck() {
        try {
            const auto address = g_getenv("DBCOWBOY_TEST_REDIS_URI");
            if (!address) throw std::runtime_error("Set DBCOWBOY_TEST_REDIS_URI to the disposable Redis fixture.");
            auto require = [](bool condition, const char* error) { if (!condition) throw std::runtime_error(error); };
            RedisWorkspace redis(address);
            require(redis.identity().ends_with(" · DB 3") && redis.databaseName() == "db3",
                "Redis endpoint identity did not use the selected database.");
            for (auto variable : {"DBCOWBOY_TEST_REDIS_CLUSTER_URI", "DBCOWBOY_TEST_REDIS_SENTINEL_URI"}) {
                if (const auto endpoint = g_getenv(variable)) {
                    bool rejected = false;
                    try { RedisWorkspace(endpoint).scan("*", "0", nullptr, true); }
                    catch (const std::invalid_argument& error) {
                        rejected = std::string_view(error.what()) == "Choose a standalone Redis endpoint for key browsing.";
                    }
                    require(rejected, "Redis accepted an unsupported topology or failed after starting the key scan.");
                }
            }
            for (const auto& [milliseconds, expected] : std::initializer_list<std::pair<int64_t, std::string_view>>{
                {-2, "Key unavailable"}, {-1, "No expiration"}, {0, "Less than 1 s"}, {999, "Less than 1 s"},
                {1000, "1 s"}, {61999, "1 m 1 s"}, {8040123, "2 h 14 m"}, {93600000, "1 d 2 h"}})
                require(RedisWorkspace::describeExpiration(milliseconds) == expected, "Redis expiration formatting failed.");
            const auto grouped = RedisWorkspace::groupKeys({"shipment:101", std::string{static_cast<char>(255), ':', '1'},
                "0xFF:1", "shipment:west:102", "standalone", ":leading", ""});
            require(grouped.size() == 4 && grouped[0].label == "shipment:*" && grouped[0].indexes == std::vector<size_t>{0, 3} &&
                grouped[1].label == "0xFF:*" && grouped[1].indexes == std::vector<size_t>{1} &&
                grouped[2].label == "0xFF:*" && grouped[2].indexes == std::vector<size_t>{2} &&
                grouped[3].label == "Other keys" && grouped[3].indexes == std::vector<size_t>{4, 5, 6},
                "Redis key grouping changed key identity or namespace order.");
            require(RedisWorkspace::hashCommandPreview(std::string{'"', '\\', '\0', static_cast<char>(255)}, "", "42") ==
                R"(HSCAN "\"\\\x00\xFF" 42 MATCH "*" COUNT 100)" &&
                RedisWorkspace::hashCommandPreview(std::string(129, '\0'), "state:*", "0").find("\"… 0 MATCH \"state:*\"") != std::string::npos,
                "Hash command preview lost binary identity, cursor, filter, or truncation.");
            const auto longKey = std::string(300, 'x');
            const auto textKey = RedisWorkspace::clipboardKey(longKey + "é");
            const auto binaryKey = RedisWorkspace::clipboardKey(longKey + std::string{'\0', static_cast<char>(255)});
            const auto emptyKey = RedisWorkspace::clipboardKey({});
            const auto controlKey = RedisWorkspace::clipboardKey("a\nb");
            require(textKey.text == longKey + "é" && !textKey.escaped && binaryKey.text == "\"" + longKey + "\\x00\\xFF\"" &&
                binaryKey.escaped && emptyKey.text == R"("")" && emptyKey.escaped && controlKey.text == R"("a\x0Ab")" && controlKey.escaped,
                "Redis clipboard formatting did not preserve the complete key.");
            for (auto invalid : {"http://localhost", "redis://localhost/-1", "redis://localhost//", "redis://localhost?tls=false",
                "redis://localhost:0", "redis://cowboy@localhost"}) {
                try { RedisWorkspace parsed(invalid); }
                catch (const std::invalid_argument&) { continue; }
                throw std::runtime_error("Redis accepted an invalid endpoint.");
            }
            std::set<std::string> keys;
            std::string cursor = "0";
            unsigned scans = 0;
            do {
                const auto page = redis.scan("scan:*", cursor, nullptr, scans == 0);
                keys.insert(page.keys.begin(), page.keys.end());
                cursor = page.cursor;
            } while (++scans < 100 && cursor != "0");
            require(scans > 1 && cursor == "0" && keys.size() == 280 &&
                std::ranges::all_of(keys, [](const auto& key) { return key.starts_with("scan:"); }),
                "Redis key scan or cursor handling failed.");
            const auto visits = redis.inspect("shipment:2048", "*", "0", nullptr);
            require(visits.type == "hash" && visits.count == 4 && visits.ttl > 0 &&
                std::ranges::any_of(visits.entries, [](const auto& field) {
                    return field.name == "binary" && field.value == "0xFF0009";
                }), "Redis hash inspection did not retain field types or TTL.");
            const auto filtered = redis.inspect("shipment:2048", "dest*", "0", nullptr);
            require(filtered.entries.size() == 1 && filtered.entries.front().value == "Salt Lake City", "Redis hash filter failed.");
            const std::string_view exactBinaryKey("shipment:bin\0key", 16);
            const auto binary = redis.inspect(exactBinaryKey, "*", "0", nullptr);
            const auto copied = RedisWorkspace::clipboardKey(exactBinaryKey);
            require(binary.entries.size() == 1 && binary.entries.front().value == "54 pending" &&
                copied.text == R"("shipment:bin\x00key")" && copied.escaped, "Redis binary key lookup or clipboard formatting failed.");
            for (const auto& [key, type, item] : {std::tuple{"summary", "string", "54 pending"}, {"stops", "list", "Boise"},
                {"tags", "set", "cold"}, {"priority", "zset", "2"}, {"events", "stream", "state = received"}}) {
                const auto inspected = redis.inspect("shipment:" + std::string(key), "*", "0", nullptr);
                require(inspected.type == type && inspected.ttl == -1 &&
                    std::ranges::any_of(inspected.entries, [&](const auto& entry) { return entry.value == item; }),
                    "Redis data type preview failed.");
            }
            require(redis.inspect("unrelated", "*", "0", nullptr).type == "none", "Redis read a key from the wrong logical database.");
            for (const auto& [type, middle, end] : {std::tuple{"list", "101", "205"},
                {"zset", "cargo-101", "cargo-205"}, {"stream", "1-101", "1-205"}}) {
                const auto key = "page:" + std::string(type);
                const auto first = redis.inspect(key, "*", "0", nullptr);
                require(first.type == type && first.count == 205 && first.entries.size() == 100 &&
                    first.cursor.starts_with(std::string(type) + ':') && first.limited == (first.type == "stream") &&
                    first.entries.front().value.find("omitted") == std::string::npos, "Redis first range page failed.");
                const auto next = redis.inspect(key, "*", first.cursor, nullptr);
                require(next.entries.size() == 100 && next.entries.front().name == middle && !next.limited, "Redis second range page failed.");
                const auto last = redis.inspect(key, "*", next.cursor, nullptr);
                require(last.entries.size() == 5 && last.entries.back().name == end && last.cursor == "0", "Redis last range page failed.");
                const auto reset = redis.inspect(key, "*", first.type == "list" ? "zset:100" : "list:100", nullptr);
                require(!reset.entries.empty() && reset.entries.front().name == first.entries.front().name,
                    "A Redis continuation for a different data type must restart at the first page.");
            }
            // Server status from INFO, and the connected clients (the fixture account may run CLIENT LIST).
            const auto parsed = ServerFacts::parseInfo("# Server\r\nredis_version:8.0.2\r\n\r\n# Stats\r\nkeyspace_hits:3\r\n");
            const auto clients = ServerFacts::parseClients("id=7 addr=127.0.0.1:5000 name= idle=0 db=3 cmd=client|list user=cowboy_reader\n");
            require(parsed.size() == 2 && parsed.at("keyspace_hits") == "3" && clients.rows.size() == 1 && clients.rows[0][3] == "3" &&
                clients.rows[0][6] == "cowboy_reader" && ServerFacts::uptime(125.0) == "2 min 5 s" && ServerFacts::hitRate(3.0, 1.0) == "75.0%",
                "Redis INFO, CLIENT LIST or formatting failed.");
            auto hasFact = [](const ServerOverview& overview, const char* name) { return std::ranges::any_of(overview.facts, [&](const auto& fact) { return fact.name == name && !fact.value.empty(); }); };
            const auto status = redis.serverStatus(nullptr);
            require(hasFact(status, "Version") && hasFact(status, "Memory in use") && !status.activity.rows.empty(), "Redis server status failed.");
            // Memory: every key in the fixture database is measured, grouped by prefix, with its type, encoding and expiry.
            const auto memory = redis.memory(nullptr);
            const auto memoryReport = RedisMemory::report(memory);
            std::map<std::string, std::vector<const RedisMemory::Key*>> prefixes;
            for (const auto& key : memory.keys) prefixes[key.prefix].push_back(&key);
            require(memory.complete && static_cast<long long>(memory.keys.size()) == memory.databaseSize && memory.databaseSize > 280 && !memory.lfu &&
                prefixes["scan"].size() == 280 && std::ranges::all_of(prefixes["scan"], [](const auto* key) {
                    return key->type == "string" && key->encoding == "embstr" && key->bytes > 0 && key->ttlMilliseconds == -1 && key->idle >= 0; }) &&
                std::ranges::any_of(prefixes["shipment"], [](const auto* key) { return key->display == "shipment:2048" && key->type == "hash" && key->ttlMilliseconds > 0; }) &&
                std::ranges::any_of(prefixes["page"], [](const auto* key) { return key->display == "page:stream" && key->type == "stream"; }) &&
                std::ranges::none_of(memory.keys, [](const auto& key) { return key.display == "unrelated"; }) &&
                memoryReport.figure && std::ranges::any_of(memoryReport.figure->marks, [](const auto& mark) { return mark.kind == "Rect" && mark.key == "scan"; }) &&
                memoryReport.sections.at(0).table.rows.size() == prefixes.size(), "The Redis memory sample was wrong.");
            require(RedisMemory::pattern("a*b?[c]") == R"(a\*b\?\[c\]:*)" && RedisMemory::prefixOf("user:1:name") == "user" &&
                RedisMemory::prefixOf(":lead").empty() && RedisMemory::prefixOf("plain").empty(), "Redis prefix patterns were not escaped.");
            // Modules: Redis 8 ships JSON, Search, time series and Bloom; the fixture adds a key of each and a Search index.
            const auto modules = redis.modules(nullptr);
            const auto modulesReport = RedisModules::report(modules);
            auto moduleKey = [&](const char* key) { return std::ranges::find(modules.keys, std::string(key), &RedisModules::ModuleKey::key); };
            if (std::ranges::any_of(modules.modules, [](const auto& m) { return m.name == "ReJSON"; })) {
                require(std::ranges::any_of(modules.modules, [](const auto& m) { return m.name == "search" && m.uses.find("ReJSON") != std::string::npos; }) &&
                    modules.indexes && modules.indexes->size() == 1 && modules.indexes->at(0).name == "module_index" && modules.indexes->at(0).on == "JSON" &&
                    modules.indexes->at(0).documents == 1 && modules.indexes->at(0).fields.find("name") != std::string::npos &&
                    moduleKey("module:json") != modules.keys.end() && moduleKey("module:json")->summary == "Root object" &&
                    moduleKey("module:temps") != modules.keys.end() && moduleKey("module:temps")->summary.find("totalSamples 2") != std::string::npos &&
                    moduleKey("module:seen") != modules.keys.end() && moduleKey("module:seen")->summary.find("Number of items inserted 1") != std::string::npos &&
                    modulesReport.figure && modulesReport.sections.at(2).table.rows.size() == modules.keys.size(), "Redis modules were read wrongly.");
                // The inspector opens module keys: JSON by path, a time series newest first, a Bloom filter's info.
                const auto json = redis.inspect("module:json", "*", "0", nullptr);
                const auto temps = redis.inspect("module:temps", "*", "0", nullptr);
                const auto seen = redis.inspect("module:seen", "*", "0", nullptr);
                std::vector<std::string> leaves;
                for (const auto& entry : json.entries) leaves.push_back(entry.name + "=" + entry.value);
                require(leaves == std::vector<std::string>{"$.name=\"Durango\"", "$.stops[0]=1", "$.stops[1]=2", "$.cold=true", "$.route.from=\"Boise\""} &&
                    temps.count == 2 && temps.entries.at(0).name == "2023-11-14 22:14:20.000Z" && temps.entries.at(0).value == "4.25" &&
                    std::ranges::any_of(seen.entries, [](const auto& e) { return e.name == "Capacity"; }), "Redis module keys did not open in the inspector.");
            } else require(modules.keys.empty() && (!modules.indexes || modules.indexes->empty()) &&
                (!modules.modules.empty() || modulesReport.caption.find("no modules") != std::string::npos),
                "A server without JSON reported module keys.");  // Homebrew Redis loads only vector sets; Redis 7 loads nothing
            const auto listed = RedisModules::parseModules("# Modules\r\nmodule:name=search,ver=80001,api=1,filters=0,usedby=[],using=[ReJSON|x],options=[handle-io-errors]\r\n");
            const auto flat = RedisModules::flattenJson(R"([{"a b":[],"c":{}}])", 10).first;
            require(listed.size() == 1 && listed[0].name == "search" && listed[0].version == "8.0.1" && listed[0].usedBy.empty() && listed[0].uses == "ReJSON, x" &&
                flat == std::vector<std::pair<std::string, std::string>>{{"$[\"a b\"]", "[]"}, {"$.c", "{}"}}, "Redis module lines or JSON paths were read wrongly.");
            std::cout << "Redis endpoint, bounded SCAN, field filtering, binary preview, TTL, data type, server status, memory and module checks passed.\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
}
