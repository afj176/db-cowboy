// `dbcowboy --check-redis`. Included inside main.cpp's anonymous namespace.
#include "redis_edits.inc"

int runRedisCheck() {
        try {
            const auto address = g_getenv("DBCOWBOY_TEST_REDIS_URI");
            const auto clusterAddress = g_getenv("DBCOWBOY_TEST_REDIS_CLUSTER_URI");
            auto require = [](bool condition, const std::string& error) { if (!condition) throw std::runtime_error(error); };
            // Reviewed edits: the staging rules, summary and commands, without a server.
            RedisEditChecks::model();
            // Slow log and latency, streams, Pub/Sub, key shape, console, cluster and live server: the pure parts.
            using Words = std::vector<std::string>;
            require(RedisConsole::tokenize(R"(GET "a b" 'c d' "x\"y" "\x41\n" plain)") == Words{"GET", "a b", "c d", "x\"y", "A\n", "plain"} &&
                RedisConsole::tokenize("   ").empty(), "The Redis console split a command line wrongly.");
            try { (void)RedisConsole::tokenize("GET \"open"); throw std::logic_error("An unclosed quote was accepted."); } catch (const std::invalid_argument&) {}
            const auto described = [](const char* name, std::vector<std::string> flags, std::vector<std::string> categories) {
                return std::optional<RedisConsole::Info>(RedisConsole::Info{name, std::move(flags), std::move(categories), 1, 1, 1});
            };
            const auto refuses = [&](const char* name, std::optional<RedisConsole::Info> info, const char* reason) {
                return RedisConsole::refusal(name, info).find(reason) != std::string::npos;
            };
            require(RedisConsole::refusal("get", described("get", {"readonly", "fast"}, {"@read", "@string", "@fast"})).empty() &&
                refuses("set", described("set", {"write", "denyoom"}, {"@write", "@string"}), "writes data") &&
                refuses("flushall", described("flushall", {"write"}, {"@keyspace", "@write", "@slow", "@dangerous"}), "writes data") &&
                refuses("slowlog|get", described("slowlog|get", {"admin", "loading", "stale"}, {"@admin", "@slow", "@dangerous"}), "administrative") &&
                refuses("keys", described("keys", {"readonly"}, {"@keyspace", "@read", "@slow", "@dangerous"}), "dangerous") &&
                refuses("eval", described("eval", {"noscript", "stale", "may_replicate"}, {"@slow", "@scripting"}), "may_replicate") &&
                refuses("subscribe", described("subscribe", {"pubsub", "noscript"}, {"@pubsub", "@slow"}), "Pub/Sub view") &&
                refuses("xread", described("xread", {"readonly", "blocking"}, {"@read", "@stream", "@blocking"}), "block") &&
                refuses("select", described("select", {"loading", "stale", "fast"}, {"@keyspace", "@fast"}), "connection") &&
                refuses("nope", std::nullopt, "doesn't know"), "The Redis console refused the wrong commands.");
            require(RedisConsole::complete("xin", {"xinfo", "xinfo|groups", "xadd", "get"}) == Words{"XINFO"} &&
                RedisConsole::complete("XINFO GR", {"xinfo", "xinfo|groups", "xinfo|stream", "xinfo|help"}) == Words{"XINFO GROUPS"} &&
                RedisConsole::lookupName({"XINFO", "groups", "k"}, {"xinfo", "xinfo|groups"}) == "xinfo|groups" &&
                RedisConsole::lookupName({"GET", "k"}, {"get"}) == "get", "Redis console completion was wrong.");
            const auto doc = [](std::vector<std::pair<const char*, RedisNode>> fields) {
                std::vector<RedisNode> items;
                for (auto& [name, value] : fields) { items.push_back(RedisNode::of(name)); items.push_back(std::move(value)); }
                return RedisNode::list(std::move(items));
            };
            const auto zrangeDocs = RedisNode::list({RedisNode::of("zrange"), doc({{"summary", RedisNode::of("Returns members in a sorted set within a range of indexes.")},
                {"since", RedisNode::of("1.2.0")}, {"arguments", RedisNode::list({
                    doc({{"name", RedisNode::of("key")}, {"type", RedisNode::of("key")}, {"display_text", RedisNode::of("key")}}),
                    doc({{"name", RedisNode::of("start")}, {"type", RedisNode::of("string")}, {"display_text", RedisNode::of("start")}}),
                    doc({{"name", RedisNode::of("sortby")}, {"type", RedisNode::of("oneof")}, {"flags", RedisNode::list({RedisNode::of("optional")})}, {"arguments", RedisNode::list({
                        doc({{"name", RedisNode::of("byscore")}, {"type", RedisNode::of("pure-token")}, {"token", RedisNode::of("BYSCORE")}}),
                        doc({{"name", RedisNode::of("bylex")}, {"type", RedisNode::of("pure-token")}, {"token", RedisNode::of("BYLEX")}})})}}),
                    doc({{"name", RedisNode::of("limit")}, {"type", RedisNode::of("block")}, {"token", RedisNode::of("LIMIT")}, {"flags", RedisNode::list({RedisNode::of("optional")})}, {"arguments", RedisNode::list({
                        doc({{"name", RedisNode::of("offset")}, {"type", RedisNode::of("integer")}, {"display_text", RedisNode::of("offset")}}),
                        doc({{"name", RedisNode::of("count")}, {"type", RedisNode::of("integer")}, {"display_text", RedisNode::of("count")}})})}}),
                    doc({{"name", RedisNode::of("member")}, {"type", RedisNode::of("string")}, {"display_text", RedisNode::of("member")}, {"flags", RedisNode::list({RedisNode::of("multiple")})}})})}})});
            require(RedisConsole::syntax(zrangeDocs) == "ZRANGE key start [BYSCORE | BYLEX] [LIMIT offset count] member [member ...] — Returns members in a sorted set within a range of indexes. (since 1.2.0)",
                "Redis syntax help was wrong: " + RedisConsole::syntax(zrangeDocs));
            require(RedisConsole::rows(RedisNode::list({RedisNode::of("a"), RedisNode::list({RedisNode::of(5LL), RedisNode{}}), RedisNode::list({})})) ==
                std::vector<RedisConsole::Row>{{"1", "text", "a"}, {"2.1", "integer", "5"}, {"2.2", "nil", "(nil)"}, {"3", "array", "(empty)"}},
                "Redis console replies were numbered wrongly.");
            require(RedisCluster::keySlot("123456789") == 12739 && RedisCluster::keySlot("foo") == 12182 &&
                RedisCluster::keySlot("{user1000}.following") == RedisCluster::keySlot("user1000") && RedisCluster::keySlot("foo{}{bar}") != RedisCluster::keySlot("bar") &&
                RedisCluster::hashTag("{cargo}:north") == "cargo" && RedisCluster::hashTag("a{}b").empty(), "Redis Cluster key slots were wrong.");
            const auto [nodeShards, nodeSelf] = RedisCluster::parseNodes(
                "07c3 10.0.0.1:7000@17000 myself,master - 0 0 1 connected 0-5460 7000\n"
                "a1b2 10.0.0.2:7001@17001 master - 0 0 2 connected 5461-16383\n"
                "ffee 10.0.0.3:7002@17002 slave a1b2 0 0 2 connected\n"
                "dead 10.0.0.4:7003@17003 master,fail - 0 0 3 disconnected\n");
            require(nodeSelf == "07c3" && nodeShards.size() == 3 && nodeShards[0].ranges == std::vector<std::pair<int, int>>{{0, 5460}, {7000, 7000}} &&
                nodeShards[0].slotCount() == 5462 && nodeShards[1].nodes.size() == 2 && nodeShards[1].nodes[1].role == "replica" &&
                nodeShards[1].nodes[1].endpoint == "10.0.0.3:7002" && nodeShards[1].nodes[1].health == "online" && nodeShards[2].nodes[0].health == "failed" &&
                RedisCluster::owner(nodeShards, 7000)->primary()->id == "07c3" && RedisCluster::owner(nodeShards, 6000)->primary()->id == "a1b2",
                "CLUSTER NODES was read wrongly.");
            {
                RedisCluster::Reading nodeReading;
                nodeReading.enabled = true; nodeReading.source = "CLUSTER NODES"; nodeReading.myself = "07c3"; nodeReading.lookupKey = "foo"; nodeReading.slot = 12182;
                nodeReading.shards = nodeShards;
                const auto nodeReport = RedisCluster::report(nodeReading);
                require(std::ranges::count_if(nodeReport.figure->marks, [](const auto& m) { return m.kind == "Rect" && m.role.starts_with("series:"); }) >= 4 &&
                    std::ranges::any_of(nodeReport.facts, [](const auto& f) { return f.name == "Key foo" && f.value.find("10.0.0.2:7001") != std::string::npos; }) &&
                    nodeReport.sections[0].table.rows.size() == 3, "The Redis Cluster report was wrong.");
            }
            require(RedisStreams::state(2, 10 * 60'000).state == "Stuck" && RedisStreams::state(2, 1000).state == "Active" &&
                RedisStreams::state(0, 2 * 3'600'000).state == "Idle" && RedisStreams::state(0, 1000).state == "Active", "Redis stream consumer states were wrong.");
            require(RedisTypes::looksGeo({3471579339700058.0, 3471579339700001.0}) && !RedisTypes::looksGeo({1, 2, 3}) && !RedisTypes::looksGeo({3471579339700058.5}) &&
                !RedisTypes::looksGeo({}) && RedisTypes::hyperloglog(std::string_view("HYLL\x01rest", 9)).encoding == "sparse" &&
                RedisTypes::hyperloglog(std::string_view("HYLL\0", 5)).encoding == "dense" && !RedisTypes::hyperloglog("plain").hll &&
                RedisTypes::positions(std::string_view("\x58\0\x20", 3)) == std::vector<long long>{1, 3, 4, 18}, "Redis key shape detection was wrong.");
            require(RedisLive::product({{"redis_version", "7.2.4"}, {"server_name", "valkey"}, {"valkey_version", "8.1.0"}}) == "Valkey 8.1.0" &&
                RedisLive::product({{"redis_version", "8.0.2"}}) == "Redis 8.0.2" && RedisLive::product({{"redis_version", "8.0.2"}, {"server_name", "redis"}}) == "Redis 8.0.2",
                "The Redis server name was wrong.");
            {
                const RedisLive::Sample liveA{RedisText::now(), {{"keyspace_hits", "10"}, {"keyspace_misses", "10"}, {"used_memory", "1000"}}};
                const RedisLive::Sample liveB{RedisText::now() + 2, {{"keyspace_hits", "40"}, {"keyspace_misses", "20"}, {"used_memory", "1500"}}};
                const auto kept = RedisLive::add(std::vector<RedisLive::Sample>(RedisLive::kept, liveA), liveB);
                require(std::abs(RedisLive::hitRate(nullptr, liveA) - 0.5) < 1e-9 && std::abs(RedisLive::hitRate(&liveA, liveB) - 0.75) < 1e-9 &&
                    std::isnan(RedisLive::hitRate(&liveA, liveA)) && kept.size() == RedisLive::kept && kept.back().at == liveB.at, "Redis live hit rates or history were wrong.");
            }
            {
                RedisLatency::Reading off;
                off.threshold = RedisLatency::thresholdFromDoctor("I'm sorry, Dave, I can't do that. Latency monitoring is disabled in this Redis instance.");
                off.slowNote = RedisLatency::slowLogDenied;
                const auto offReport = RedisLatency::report(off);
                require(std::ranges::any_of(offReport.facts, [](const auto& f) { return f.name == "Latency monitor" && f.value.starts_with("Off"); }) &&
                    offReport.sections[1].note == RedisLatency::monitorOff && offReport.sections[0].note == RedisLatency::slowLogDenied && !offReport.figure &&
                    RedisLatency::thresholdFromDoctor("Dave, no latency spike was observed").empty(),
                    "The Redis latency report didn't say monitoring is off or the slow log is denied.");
            }
            {
                const auto targets = RedisPubSub::targets("news  alerts:* news room[12]");
                require(targets.channels == Words{"news"} && targets.patterns == Words{"alerts:*", "room[12]"}, "Redis Pub/Sub targets were split wrongly.");
                try { (void)RedisPubSub::targets("  "); throw std::logic_error("An empty Pub/Sub target was accepted."); } catch (const std::invalid_argument&) {}
            }
            {
                const auto two = RedisFigures::bins({1, 2, 3, 4}, 2);
                const auto same = RedisFigures::bins({5, 5}, 4);
                require(two.size() == 2 && two[0].count == 2 && two[1].count == 2 && same.size() == 1 && same[0].count == 2 &&
                    std::ranges::count_if(RedisFigures::sparklines({{"Memory", {1, 2, 3}, "3", "teal", ""}}, 600).marks, [](const auto& m) { return m.kind == "Line"; }) == 3,
                    "Redis figure layouts were wrong.");
            }
            if (clusterAddress) {
                // A one-node Redis Cluster holding all 16,384 slots (.github/fixtures/redis-cluster.sh).
                RedisWorkspace node(clusterAddress);
                const auto state = node.clusterState("{cargo}:north", nullptr);
                const auto report = RedisCluster::report(state);
                const auto* primary = state.shards.size() == 1 ? state.shards[0].primary() : nullptr;
                require(state.enabled && state.info.contains("cluster_state") && state.info.at("cluster_state") == "ok" && state.source == "CLUSTER SHARDS" &&
                    primary && state.shards[0].ranges == std::vector<std::pair<int, int>>{{0, 16383}} && node.identity().starts_with(primary->endpoint + " ") &&
                    primary->health == "online" && state.slot == RedisCluster::keySlot("cargo") && state.keysInSlot == 2 && state.myself == primary->id &&
                    std::ranges::any_of(report.facts, [](const auto& f) { return f.name == "Slots assigned" && f.value.starts_with("16,384"); }) && report.figure,
                    "The Redis Cluster view was wrong: " + state.note);
                std::set<std::string> listed;
                std::string at = "0";
                bool firstPage = true;
                do {
                    const auto page = node.scan("*", at, nullptr, firstPage);
                    firstPage = false;
                    listed.insert(page.keys.begin(), page.keys.end());
                    at = page.cursor;
                } while (at != "0");
                const auto inspected = node.inspect("{cargo}:north", "*", "0", nullptr);
                const auto get = node.runCommand("GET {cargo}:east", nullptr);
                require(listed == std::set<std::string>{"{cargo}:north", "{cargo}:east", "depot"} && inspected.type == "string" &&
                    inspected.entries.size() == 1 && inspected.entries[0].value == "crate north" && get.reply.value() == "crate east",
                    "Keys on the Redis Cluster node weren't read.");
                std::string numbered(clusterAddress);
                while (numbered.ends_with('/')) numbered.pop_back();
                bool refused = false;
                try { (void)RedisWorkspace(numbered + "/3").scan("*", "0", nullptr, true); }
                catch (const std::invalid_argument& error) { refused = std::string_view(error.what()).find("only database 0") != std::string_view::npos; }
                require(refused, "A cluster connection to database 3 was accepted.");
            }
            if (!address) {
                require(clusterAddress != nullptr, "Set DBCOWBOY_TEST_REDIS_URI to the disposable Redis fixture.");
                std::cout << "Redis endpoint, value preview and cluster checks passed.\n";
                return 0;
            }
            RedisWorkspace redis(address);
            require(redis.identity().ends_with(" · DB 3") && redis.databaseName() == "db3",
                "Redis endpoint identity did not use the selected database.");
            if (const auto endpoint = g_getenv("DBCOWBOY_TEST_REDIS_SENTINEL_URI")) {
                bool rejected = false;
                try { RedisWorkspace(endpoint).scan("*", "0", nullptr, true); }
                catch (const std::invalid_argument& error) {
                    rejected = std::string_view(error.what()) == "Choose a standalone Redis endpoint or a Redis Cluster node for key browsing.";
                }
                require(rejected, "Redis accepted a Sentinel endpoint or failed after starting the key scan.");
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
                    modules.indexes && std::ranges::any_of(*modules.indexes, [](const auto& i) {
                        return i.name == "module_index" && i.on == "JSON" && i.documents == 1 && i.fields.find("name") != std::string::npos && i.prefixes.find("module:") != std::string::npos;
                    }) &&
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
            } else require(std::ranges::all_of(modules.keys, [](const auto& k) { return k.type == "vectorset"; }) && (!modules.indexes || modules.indexes->empty()) &&
                (!modules.modules.empty() || modulesReport.caption.find("no modules") != std::string::npos),
                "A server without JSON reported module keys.");  // Homebrew Redis loads only vector sets (the fixture adds one); Redis 7 loads nothing
            const auto listed = RedisModules::parseModules("# Modules\r\nmodule:name=search,ver=80001,api=1,filters=0,usedby=[],using=[ReJSON|x],options=[handle-io-errors]\r\n");
            const auto flat = RedisModules::flattenJson(R"([{"a b":[],"c":{}}])", 10).first;
            require(listed.size() == 1 && listed[0].name == "search" && listed[0].version == "8.0.1" && listed[0].usedBy.empty() && listed[0].uses == "ReJSON, x" &&
                flat == std::vector<std::pair<std::string, std::string>>{{"$[\"a b\"]", "[]"}, {"$.c", "{}"}}, "Redis module lines or JSON paths were read wrongly.");
            // Search: the fixture's cargo_index (text, tag and a 3-dimensional cosine vector field) and vectors:cargo.
            const auto targets = redis.searchTargets(nullptr);
            const bool hasSearch = std::ranges::any_of(modules.modules, [](const auto& m) { return m.name == "search"; });
            const bool hasSets = !targets.sets.empty();
            require(hasSets ? targets.sets.size() == 1 && targets.sets[0].key == "vectors:cargo" && targets.sets[0].size == 3 && targets.sets[0].dimensions == 3 &&
                    !targets.sets[0].quantization.empty() && targets.setNote.empty()
                : targets.setNote.empty() && std::ranges::none_of(modules.keys, [](const auto& k) { return k.type == "vectorset"; }),
                "Redis vector sets were read wrongly.");
            auto labels = [](const SearchHits::Search& search) {
                std::vector<std::string> names;
                for (const auto& hit : search.hits) names.push_back(hit.label);
                return names;
            };
            if (hasSets) {
                const auto near = redis.searchVectorSet(targets.sets[0], "[1, 0.1, 0]", 5, nullptr);
                const auto byName = redis.searchVectorSet(targets.sets[0], "north", 2, nullptr);
                require(near.kind == "Vector" && near.measure == "similarity" && !near.lowerIsCloser &&
                    labels(near) == std::vector<std::string>{"north", "northeast", "east"} &&
                    std::ranges::any_of(near.hits[0].fields, [](const auto& f) { return f.first == "attributes" && f.second.find("cold") != std::string::npos; }) &&
                    near.hits[0].score >= near.hits[1].score && near.hits[1].score >= near.hits[2].score &&
                    labels(byName) == std::vector<std::string>{"north", "northeast"}, "Redis vector set search was wrong.");
                try { (void)redis.searchVectorSet(targets.sets[0], "[1, 0]", 5, nullptr); throw std::logic_error("A 2-number vector searched a 3-dimensional set."); }
                catch (const std::invalid_argument& error) { require(std::string_view(error.what()).find("3 numbers") != std::string_view::npos, "The vector set's dimensions weren't explained."); }
            }
            if (hasSearch) {
                const auto cargo = std::ranges::find(targets.indexes, std::string("cargo_index"), &RedisSearch::Index::name);
                require(cargo != targets.indexes.end() && cargo->on == "HASH" && cargo->documents == 3 && cargo->vectors.size() == 1 &&
                    cargo->vectors[0].name == "embedding" && cargo->vectors[0].dataType == "FLOAT32" && cargo->vectors[0].dimensions == 3 &&
                    cargo->vectors[0].metric == "COSINE" && cargo->vectors[0].algorithm == "FLAT" &&
                    cargo->fields.find("title TEXT") != std::string::npos && cargo->fields.find("kind TAG") != std::string::npos &&
                    std::ranges::any_of(targets.indexes, [](const auto& i) { return i.name == "module_index" && i.vectors.empty(); }),
                    "Redis Search indexes were read wrongly.");
                const auto words = redis.searchIndex(*cargo, "cold", 10, nullptr);
                const auto tagged = redis.searchIndex(*cargo, "@kind:{dry}", 10, nullptr);
                const auto knn = redis.searchIndex(*cargo, "[0, 1, 0]", 3, nullptr);
                const auto searchReport = RedisSearch::report(targets, &knn, "");
                require(words.kind == "Text" && words.measure == "relevance" && words.hits.size() == 2 &&
                    std::ranges::all_of(words.hits, [](const auto& h) {
                        return h.score > 0 && h.label.starts_with("cargo:") && std::ranges::any_of(h.fields, [](const auto& f) { return f.first == "title"; }) &&
                            std::ranges::none_of(h.fields, [](const auto& f) { return f.first == "embedding"; });
                    }) &&
                    labels(tagged) == std::vector<std::string>{"cargo:east"} &&
                    knn.kind == "Vector" && knn.measure == "cosine distance" && knn.lowerIsCloser &&
                    labels(knn) == std::vector<std::string>{"cargo:east", "cargo:northeast", "cargo:north"} &&
                    std::abs(knn.hits[0].score) < 1e-6 && std::abs(knn.hits[2].score - 1) < 1e-6 &&
                    searchReport.sections.at(0).title == "Neighbours" && searchReport.sections[0].table.rows.size() == 3 &&
                    searchReport.sections.at(1).table.rows.size() == targets.indexes.size() &&
                    std::ranges::count_if(searchReport.figure->marks, [](const auto& m) { return m.kind == "Rect" && m.role == "accent"; }) == 1,
                    "Redis Search was wrong.");
                for (const char* bad : {"[1, 2]", "@kind:{"}) {
                    try { (void)redis.searchIndex(*cargo, bad, 3, nullptr); throw std::logic_error(std::string("Redis accepted a bad search: ") + bad); }
                    catch (const std::invalid_argument&) {}
                }
                try {
                    (void)redis.searchIndex(*std::ranges::find(targets.indexes, std::string("module_index"), &RedisSearch::Index::name), "[1, 2, 3]", 3, nullptr);
                    throw std::logic_error("A vector searched an index without vectors.");
                } catch (const std::invalid_argument& error) {
                    require(std::string_view(error.what()).find("no vector field") != std::string_view::npos, "An index without vectors wasn't explained.");
                }
            } else require(targets.indexNote.find("isn't loaded") != std::string::npos && targets.indexes.empty(), "A server without Search listed Search indexes.");
            const auto [attributeFields, attributeVectors] = RedisSearch::readAttributes({
                {"identifier", "t", "attribute", "t", "type", "TEXT", "WEIGHT", "1", "SORTABLE"},
                {"identifier", "v", "attribute", "v", "type", "VECTOR", "algorithm", "HNSW", "data_type", "FLOAT64", "dim", "4", "distance_metric", "L2"}});
            require(attributeFields == "t TEXT, v VECTOR" && attributeVectors.size() == 1 && attributeVectors[0].name == "v" && attributeVectors[0].dataType == "FLOAT64" &&
                attributeVectors[0].dimensions == 4 && attributeVectors[0].metric == "L2" && attributeVectors[0].algorithm == "HNSW" &&
                RedisSearch::blob(attributeVectors[0], {1, 2, 3, 4}).size() == 32 && RedisSearch::measure("IP") == "inner product distance",
                "Redis Search attributes were read wrongly.");
            // Slow log and latency: the fixture's two busy scripts are in the slow log and the latency monitor's "command" event.
            const auto latency = redis.latency(nullptr);
            const auto latencyReport = RedisLatency::report(latency);
            require(latency.slowNote.empty() && latency.latencyNote.empty() &&
                std::ranges::count_if(latency.slow, [](const auto& e) { return !e.arguments.empty() && e.arguments[0] == "EVAL" && e.micros >= 20'000; }) >= 2 &&
                std::ranges::all_of(latency.slow, [](const auto& e) { return !e.client.empty(); }) && latency.slowLength >= static_cast<long long>(latency.slow.size()) &&
                std::ranges::any_of(latency.events, [](const auto& e) { return e.name == "command" && e.max >= 20; }) &&
                latency.history.contains("command") && latency.history.at("command").size() >= 2 && latency.threshold != "0" &&
                std::ranges::any_of(latencyReport.figure->marks, [](const auto& m) { return m.kind == "Dot" && m.key == "command"; }) &&
                std::ranges::any_of(latencyReport.facts, [](const auto& f) { return f.name == "Latency monitor" && f.value.starts_with("On"); }) &&
                latencyReport.sections[0].table.rows.size() == latency.slow.size(),
                "The Redis slow log or latency monitor was read wrongly: " + latency.slowNote + " " + latency.latencyNote);
            // Streams: stream:orders has groups shippers (lag 2, alice holding two entries, bob none) and audit (lag 5).
            const auto streams = redis.streams("stream:orders", nullptr);
            const auto streamsReport = RedisStreams::report(streams);
            const auto group = [&](const char* name) { return std::ranges::find(streams.groups, std::string(name), &RedisStreams::Group::name); };
            const auto shippers = group("shippers"), audit = group("audit");
            const auto summary = std::ranges::find(streams.summaries, std::string("shippers"), &RedisStreams::Summary::group);
            std::vector<std::string> pendingIds;
            for (const auto& p : streams.pending) pendingIds.push_back(p.id);
            require(streams.key == "stream:orders" && std::ranges::any_of(streams.streams, [](const auto& s) { return s.first == "stream:orders" && s.second == 5; }) &&
                std::ranges::any_of(streams.streams, [](const auto& s) { return s.first == "page:stream"; }) &&
                streams.info.at("length") == "5" && streams.info.at("first-entry") == "1-1" && streams.info.at("last-entry") == "1-5" &&
                shippers != streams.groups.end() && shippers->consumers == 2 && shippers->pending == 2 && shippers->lastDelivered == "1-3" &&
                shippers->entriesRead == 3 && shippers->lag == 2 && audit != streams.groups.end() && audit->pending == 0 && audit->lag == 5 &&
                std::ranges::any_of(streams.consumers, [](const auto& c) { return c.group == "shippers" && c.name == "alice" && c.pending == 2; }) &&
                std::ranges::any_of(streams.consumers, [](const auto& c) { return c.name == "bob" && c.pending == 0; }) &&
                summary != streams.summaries.end() && summary->count == 2 && summary->lowest == "1-1" && summary->highest == "1-2" &&
                summary->consumers == std::vector<std::pair<std::string, long long>>{{"alice", 2}} &&
                pendingIds == Words{"1-1", "1-2"} && std::ranges::all_of(streams.pending, [](const auto& p) { return p.consumer == "alice" && p.deliveries == 1; }) &&
                std::ranges::any_of(streamsReport.figure->marks, [](const auto& m) { return m.key == "audit"; }) && streamsReport.sections[1].table.rows.size() == 2,
                "Redis streams were read wrongly: " + streams.fullNote);
            const auto firstStream = redis.streams("", nullptr);
            require(!firstStream.streams.empty() && firstStream.key == firstStream.streams[0].first, "The Redis streams view didn't open the first stream.");
            // Key shape: a sorted set's histogram, a geo set's positions, a HyperLogLog's estimate and a bitmap's bits.
            const auto scores = redis.shape("shape:scores", nullptr);
            const auto depots = redis.shape("shape:depots", nullptr);
            const auto visitors = redis.shape("shape:visitors", nullptr);
            const auto active = redis.shape("shape:active", nullptr);
            const auto hashShape = redis.shape("shipment:2048", nullptr);
            const auto scoresReport = RedisTypes::report(scores);
            long long binned = 0;
            for (const auto& row : scoresReport.sections[0].table.rows) binned += std::atoll(row[2].c_str());
            require(scores.kind == "zset" && scores.count == 40 && !scores.sampled && scores.scores.size() == 40 && binned == 40 &&
                std::ranges::count_if(scoresReport.figure->marks, [](const auto& m) { return m.kind == "Rect" && m.role == "teal"; }) == 20 &&
                depots.kind == "geo" && depots.count == 3 && depots.places.size() == 3 &&
                std::ranges::any_of(depots.places, [](const auto& p) { return p.label == "Boise" && std::abs(p.longitude + 116.2023) < 1e-3 && std::abs(p.latitude - 43.615) < 1e-3; }) &&
                std::ranges::count_if(RedisTypes::report(depots).figure->marks, [](const auto& m) { return m.kind == "Dot"; }) == 3 &&
                visitors.kind == "hyperloglog" && visitors.count == 4 && visitors.encoding == "sparse" &&
                active.kind == "bitmap" && active.count == 4 && active.firstSet == 1 && active.firstClear == 0 && active.bytes == 2 &&
                active.setBits == std::vector<long long>{1, 3, 4, 10} &&
                std::ranges::count_if(RedisTypes::report(active).figure->marks, [](const auto& m) { return m.role == "accent"; }) == 4 &&
                hashShape.kind == "other" && RedisTypes::report(hashShape).caption.find("sorted sets") != std::string::npos,
                "Redis key shapes were read wrongly.");
            // Console: reads run, writes and admin commands are refused before they are sent, Search runs on database 0.
            const auto names = redis.commandNames(nullptr);
            const auto got = redis.runCommand("GET shipment:summary", nullptr);
            const auto groupsRun = redis.runCommand("XINFO GROUPS stream:orders", nullptr);
            const auto missingRun = redis.runCommand("HGET shipment:2048 nothing", nullptr);
            const auto help = redis.commandHelp("ZRANGE shape:scores 0", nullptr);
            require(names.contains("get") && names.contains("xinfo|groups") && got.refused.empty() && got.reply.value() == "54 pending" && got.database == 3 &&
                groupsRun.refused.empty() && groupsRun.command && groupsRun.command->name == "xinfo|groups" &&
                std::ranges::any_of(RedisConsole::rows(groupsRun.reply), [](const auto& r) { return r.value == "shippers"; }) &&
                missingRun.reply.isNil() && help.starts_with("ZRANGE key start stop") && help.find("since") != std::string::npos &&
                RedisConsole::report(got).sections[0].table.rows.size() == 1,
                "The Redis console didn't run reads: " + got.refused + " " + got.reply.flat() + " / " + help);
            for (const auto& [line, reason] : std::initializer_list<std::pair<const char*, const char*>>{
                {"SET shipment:summary changed", "writes"}, {"FLUSHALL", "writes"}, {"SLOWLOG GET 1", "administrative"}, {"SELECT 0", "connection"},
                {"CONFIG GET maxmemory", "administrative"}, {"SUBSCRIBE cowboy:news", "Pub/Sub"}, {"EVAL \"return 1\" 0", "EVAL_RO"}, {"NOSUCHCOMMAND", "doesn't know"}}) {
                const auto refused = redis.runCommand(line, nullptr);
                require(refused.refused.find(reason) != std::string::npos && refused.reply.isNil() && RedisConsole::report(refused).sections.empty(),
                    std::string("The Redis console didn't refuse ") + line + ": " + refused.refused);
            }
            const auto stillThere = redis.inspect("shipment:summary", "*", "0", nullptr);
            require(stillThere.entries.size() == 1 && stillThere.entries[0].value == "54 pending", "A refused console write changed the key.");
            if (hasSearch) {
                const auto searched = redis.runCommand("FT.SEARCH cargo_index cold NOCONTENT", nullptr);
                require(searched.database == 0 && !searched.reply.all().empty() && searched.reply.all()[0].value() == "2" &&
                    std::ranges::any_of(RedisConsole::report(searched).facts, [](const auto& f) { return f.value.find("database 0") != std::string::npos; }),
                    "The console's FT.SEARCH didn't run on database 0: " + searched.refused + " " + searched.reply.flat());
            }
            // Cluster on a standalone server: not in cluster mode, but the key's slot is still worked out.
            const auto standalone = redis.clusterState("{cargo}:north", nullptr);
            require(!standalone.enabled && standalone.slot == RedisCluster::keySlot("cargo") &&
                std::ranges::any_of(RedisCluster::report(standalone).facts, [](const auto& f) { return f.value.starts_with("Off"); }),
                "A standalone Redis server was described as a cluster.");
            // Live server card: two samples drawn as five sparklines, with the server's name.
            const auto liveFirst = redis.liveSample(nullptr);
            g_usleep(1'100'000);
            const auto history = RedisLive::add({liveFirst}, redis.liveSample(nullptr));
            const auto liveReport = RedisLive::report(history);
            require(std::ranges::any_of(liveReport.facts, [](const auto& f) { return f.name == "Server" && (f.value.starts_with("Redis ") || f.value.starts_with("Valkey ")); }) &&
                std::ranges::any_of(liveReport.facts, [](const auto& f) { return f.name == "Eviction policy"; }) &&
                std::ranges::count_if(liveReport.figure->marks, [](const auto& m) { return m.kind == "Dot"; }) == 5 && liveReport.sections[0].table.rows.size() == 2 &&
                std::ranges::any_of(liveReport.facts, [](const auto& f) { return f.name == "Persistence" && f.value.find("Append-only file") != std::string::npos; }) &&
                std::ranges::any_of(status.facts, [](const auto& f) { return f.name == "Version" && f.value.starts_with("Redis "); }),
                "The Redis live server card was wrong.");
            // Pub/Sub: listen to a channel and a pattern, publish as the fixture's publisher, and see both messages arrive.
            {
                const auto overviewBefore = redis.pubSub(nullptr);
                RedisPubSub::Feed feed("cowboy:news cowboy:alerts:*");
                std::unique_ptr<GCancellable, decltype(&g_object_unref)> stop(g_cancellable_new(), g_object_unref);
                auto listening = std::async(std::launch::async, [&] { redis.listen(RedisPubSub::targets(feed.target), feed, stop.get()); });
                RedisPubSub::Overview during;
                for (int wait = 0; wait < 50; ++wait) {
                    during = redis.pubSub(nullptr);
                    if (std::ranges::any_of(during.channels, [](const auto& c) { return c.first == "cowboy:news" && c.second >= 1; }) && during.patterns >= 1) break;
                    g_usleep(100'000);
                }
                // The publisher may only PUBLISH; it speaks RESP with hiredis.
                std::unique_ptr<GUri, decltype(&g_uri_unref)> uri(g_uri_parse(address, G_URI_FLAGS_HAS_PASSWORD, nullptr), g_uri_unref);
                std::unique_ptr<redisContext, decltype(&redisFree)> publisher(redisConnect(g_uri_get_host(uri.get()), g_uri_get_port(uri.get())), redisFree);
                require(publisher && !publisher->err, "The fixture's publisher couldn't connect.");
                const auto send = [&](const char* format, auto... arguments) {
                    std::unique_ptr<redisReply, decltype(&freeReplyObject)> reply(static_cast<redisReply*>(redisCommand(publisher.get(), format, arguments...)), freeReplyObject);
                    return reply ? (reply->type == REDIS_REPLY_INTEGER ? std::to_string(reply->integer) : reply->str ? std::string(reply->str, reply->len) : "") : "";
                };
                require(send("AUTH %s %s", "cowboy_publisher", "cowboy-redis-fixture-publisher") == "OK", "The fixture's publisher couldn't sign in.");
                require(send("PUBLISH %s %s", "cowboy:news", "fresh crates") == "1" && send("PUBLISH %s %b", "cowboy:alerts:north", "cold\0chain", size_t{10}) == "1",
                    "The fixture's messages had no subscriber.");
                for (int wait = 0; wait < 50 && feed.received() < 2; ++wait) g_usleep(100'000);
                g_cancellable_cancel(stop.get());
                listening.get();
                feed.stop();
                const auto heard = feed.newest();
                const auto feedReport = RedisPubSub::report(overviewBefore, &feed);
                require(std::ranges::any_of(during.channels, [](const auto& c) { return c.first == "cowboy:news" && c.second >= 1; }) && during.patterns >= 1 &&
                    overviewBefore.note.empty(), "PUBSUB CHANNELS, NUMSUB or NUMPAT were read wrongly.");
                require(!feed.isListening() && heard.size() == 2 &&
                    std::ranges::any_of(heard, [](const auto& m) { return m.channel == "cowboy:news" && m.pattern.empty() && m.payload == "fresh crates"; }) &&
                    std::ranges::any_of(heard, [](const auto& m) { return m.channel == "cowboy:alerts:north" && m.pattern == "cowboy:alerts:*" && m.payload == "0x636F6C6400636861696E"; }) &&
                    feedReport.sections[0].table.rows.size() == 2 &&
                    std::ranges::any_of(feedReport.facts, [](const auto& f) { return f.name == "Messages received" && f.value == "2"; }),
                    "Redis Pub/Sub messages didn't arrive.");
            }
            // Reviewed edits (DBCOWBOY_TEST_EDITS=1): the writer derived from the reader, on database 3 and the cluster node.
            const bool edits = g_strcmp0(g_getenv("DBCOWBOY_TEST_EDITS"), "1") == 0;
            if (edits) RedisEditChecks::run(address, clusterAddress);
            std::cout << "Redis endpoint, bounded SCAN, field filtering, binary preview, TTL, data type, server status, memory, module, search, slow log, latency, stream, key shape, console, cluster, live server and Pub/Sub checks passed." <<
                (edits ? " Reviewed edits passed." : "") << '\n';
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
}
