// Reviewed typed edits on Redis (README, Redis): the pure rules always, and with DBCOWBOY_TEST_EDITS=1 the fixture's
// edits:* keys in database 3 and the one-node cluster. The writer (cowboy_writer, which may write only edits:*) is the
// reader's address with the writer's name and password. Each run first puts edits:* back as redis.sh made them, and
// again at the end. Included by selftest/redis.inc; the same scenarios as the Windows edition's EditChecks.cs.

namespace RedisEditChecks {

using Kind = RedisEdits::Kind;
using Change = RedisEdits::Change;

inline void require(bool condition, const std::string& detail) {
    if (!condition) throw std::runtime_error("Redis edits: " + detail);
}

inline Change make(Kind kind, std::string key, std::string part = {}, int64_t index = 0) {
    Change change;
    change.kind = kind;
    change.key = std::move(key);
    change.part = std::move(part);
    change.index = index;
    return change;
}

// The pure parts: conflicts between staged changes, the summary, and the commands as the review shows them.
inline void model() {
    RedisEdits::Batch batch;
    const auto ok = [&](Change c) { return !batch.add(std::move(c), false).has_value(); };
    const auto refused = [&](Change c, const std::string& expected) {
        const auto message = batch.add(std::move(c), false);
        return message && message->find(expected) != std::string::npos;
    };
    require(ok(make(Kind::hashSet, "h", "a")) && ok(make(Kind::hashDelete, "h", "b")) &&
        refused(make(Kind::hashDelete, "h", "a"), "This field of h already has a pending change") &&
        ok(make(Kind::expire, "h")) && refused(make(Kind::persist, "h"), "pending TTL change") &&
        refused(make(Kind::remove, "h"), "h already has a pending change") &&
        ok(make(Kind::stringSet, "s")) && refused(make(Kind::stringSet, "s"), "The value of s") &&
        refused(make(Kind::rename, "r", "s"), "s already has a pending change") &&
        ok(make(Kind::rename, "r", "r2")) && refused(make(Kind::setAdd, "r2", "m"), "r2 already has a pending change") &&
        ok(make(Kind::listSet, "l", "", 2)) && ok(make(Kind::listRemove, "l", "", 0)) &&
        refused(make(Kind::listSet, "l", "", 1), "Positions in l shift") &&
        refused(make(Kind::listPushLeft, "l"), "Positions in l shift") && ok(make(Kind::listPushRight, "l")) &&
        ok(make(Kind::jsonSet, "j", "$.route")) && refused(make(Kind::jsonSet, "j", "$.route.to"), "overlaps") &&
        ok(make(Kind::jsonSet, "j", "$.router")), "Staging rules were wrong.");
    require(batch.summaryText() == "10 pending changes · 6 keys · nothing has been written yet", "The summary was wrong: " + batch.summaryText());
    RedisEdits::Batch cluster;
    require(!cluster.add(make(Kind::setAdd, "edits:{t}:a", "m"), true) && !cluster.add(make(Kind::setAdd, "edits:{t}:b", "m"), true) &&
        cluster.add(make(Kind::setAdd, "edits:other", "m"), true) == RedisEdits::slotRule &&
        RedisEdits::Batch{}.add(make(Kind::rename, "edits:a", "edits:b"), true) == RedisEdits::slotRule, "The cluster slot rule was wrong.");
    RedisEdits::Batch full;
    for (size_t i = 0; i < RedisEdits::Batch::limit; ++i) (void)full.add(make(Kind::listPushRight, "l"), false);
    const auto over = full.add(make(Kind::listPushRight, "l"), false);
    require(over && over->find("at most 1,000") != std::string::npos, "A batch took more than 1,000 changes.");
    auto removal = make(Kind::listRemove, "edits:list");
    removal.marker = "dbcowboy:removing:x";
    std::vector<std::string> shown;
    for (const auto& command : RedisEdits::commands(removal)) shown.push_back(RedisEdits::show(command));
    auto binary = make(Kind::stringSet, "k");
    binary.value = std::string{static_cast<char>(0xFF), '\0', '"'};
    auto entry = make(Kind::streamAdd, "s");
    entry.fields = {{"a", "1\n2"}};
    std::optional<std::string> none, bad;
    const auto fields = RedisEdits::parseFields("a=1\nb = two\n\n", none);
    int64_t ms = 0;
    require(shown == std::vector<std::string>{R"(LSET "edits:list" "0" "dbcowboy:removing:x")", R"(LREM "edits:list" "1" "dbcowboy:removing:x")"} &&
        RedisEdits::show(RedisEdits::commands(binary)[0]) == R"(SET "k" "\xFF\x00\"" "KEEPTTL")" &&
        RedisEdits::show(RedisEdits::commands(entry)[0]) == R"(XADD "s" "*" "a" "1\n2")" &&
        RedisEdits::quote(std::string(2000, 'x')).ends_with("… (2,000 bytes)") &&
        !RedisEdits::checkScore("2.5") && !RedisEdits::checkScore("-inf") && RedisEdits::checkScore("nan") && RedisEdits::checkScore("x") &&
        !RedisEdits::checkJson(R"({"a":1})") && RedisEdits::checkJson("{a:1}") &&
        RedisEdits::jsonParent("$.route.to") == std::optional<std::string>("$.route") && !RedisEdits::jsonParent("$[0]") && !RedisEdits::jsonParent("$.a b") &&
        fields.size() == 2 && !none && fields[1].second == " two" &&
        RedisEdits::parseFields("novalue", bad).empty() && bad &&
        !RedisEdits::parseTtl("1.5", ms) && ms == 1500 && RedisEdits::parseTtl("0", ms),
        "Commands, quoting or input parsing were wrong.");
}

// The writer's address: the reader's, with the writer's name and password.
inline std::string writer(const std::string& reader) {
    const auto scheme = reader.find("://"), at = reader.find('@');
    require(scheme != std::string::npos && at != std::string::npos && at > scheme, "The reader's address has no credentials: " + reader);
    return reader.substr(0, scheme + 3) + "cowboy_writer:cowboy-redis-writer" + reader.substr(at);
}

// A plain hiredis connection as the writer, for resets and someone else's concurrent writes.
struct Raw {
    std::unique_ptr<redisContext, decltype(&redisFree)> context{nullptr, redisFree};
    using Reply = std::unique_ptr<redisReply, decltype(&freeReplyObject)>;

    Raw(const std::string& address, bool cluster) {
        std::unique_ptr<GUri, decltype(&g_uri_unref)> uri(g_uri_parse(address.c_str(), G_URI_FLAGS_HAS_PASSWORD, nullptr), g_uri_unref);
        require(uri != nullptr, "The writer's address doesn't parse.");
        context.reset(redisConnect(g_uri_get_host(uri.get()), g_uri_get_port(uri.get()) > 0 ? g_uri_get_port(uri.get()) : 6379));
        require(context && !context->err, "The writer couldn't connect.");
        require(text(run({"AUTH", g_uri_get_user(uri.get()), g_uri_get_password(uri.get())})) == "OK", "The writer couldn't sign in.");
        const std::string path = g_uri_get_path(uri.get());
        if (!cluster && path.size() > 1) require(text(run({"SELECT", path.substr(1)})) == "OK", "The writer couldn't select its database.");
    }

    Reply run(const std::vector<std::string>& command) {
        std::vector<const char*> values;
        std::vector<size_t> sizes;
        for (const auto& part : command) { values.push_back(part.data()); sizes.push_back(part.size()); }
        Reply reply(static_cast<redisReply*>(redisCommandArgv(context.get(), static_cast<int>(values.size()), values.data(), sizes.data())), freeReplyObject);
        require(reply != nullptr, "The writer's connection failed.");
        return reply;
    }

    static std::string text(const Reply& reply) {
        if (!reply) return {};
        if (reply->type == REDIS_REPLY_INTEGER) return std::to_string(reply->integer);
        return reply->str ? std::string(reply->str, reply->len) : std::string{};
    }
};

// Puts the edits:* keys of database 3 back as .github/fixtures/redis.sh made them.
inline void reset(const std::string& address, bool json) {
    Raw raw(address, false);
    std::string cursor = "0";
    std::vector<std::string> found;
    do {
        const auto page = raw.run({"SCAN", cursor, "MATCH", "edits:*", "COUNT", "1000"});
        require(page->type == REDIS_REPLY_ARRAY && page->elements == 2, "SCAN of edits:* failed.");
        cursor = std::string(page->element[0]->str, page->element[0]->len);
        for (size_t i = 0; i < page->element[1]->elements; ++i) found.emplace_back(page->element[1]->element[i]->str, page->element[1]->element[i]->len);
    } while (cursor != "0");
    std::vector<std::vector<std::string>> commands;
    for (const auto& key : found) commands.push_back({"DEL", key});
    commands.push_back({"SET", "edits:string", "first draft"});
    commands.push_back({"HSET", "edits:hash", "state", "received", "destination", "Boise"});
    commands.push_back({"RPUSH", "edits:list", "Portland", "Boise", "Ogden"});
    commands.push_back({"SADD", "edits:set", "cold", "dry"});
    commands.push_back({"ZADD", "edits:zset", "1", "normal", "2", "rush"});
    commands.push_back({"XADD", "edits:stream", "1-1", "state", "received"});
    commands.push_back({"SET", "edits:expiring", "soon", "EX", "86400"});
    if (json) commands.push_back({"JSON.SET", "edits:json", "$", R"({"name":"Durango","route":{"from":"Boise"},"stops":[1,2]})"});
    for (const auto& command : commands) {
        const auto reply = raw.run(command);
        require(reply->type != REDIS_REPLY_ERROR, "The edits:* keys couldn't be reset: " + Raw::text(reply));
    }
}

inline std::vector<std::string> entries(const RedisWorkspace& session, const std::string& key) {
    std::vector<std::string> out;
    for (const auto& entry : session.inspect(key, "*", "0", nullptr).entries) out.push_back(entry.name + "=" + entry.value);
    return out;
}

inline std::vector<std::string> sorted(std::vector<std::string> values) { std::ranges::sort(values); return values; }

inline void expectApplyFailure(const RedisWorkspace& session, const std::vector<Change>& changes, const std::function<bool(const std::string&)>& matches,
                               const std::string& what) {
    try { RedisEditsAccess::apply(session, changes, nullptr); }
    catch (const RedisEdits::PartialApply& error) { require(false, what + " partly applied: " + error.what()); }
    catch (const std::runtime_error& error) { require(matches(error.what()), what + " said: " + error.what()); return; }
    require(false, what + " was applied.");
}

// A one-node cluster: a batch in one slot applies; a key in another slot can't join it.
inline void cluster(const std::string& reader) {
    const auto address = writer(reader);
    const std::vector<std::string> keys{"edits:{crate}:a", "edits:{crate}:b", "edits:other"};
    const auto clean = [&] { Raw raw(address, true); for (const auto& key : keys) raw.run({"DEL", key}); };
    clean();
    try {
        RedisWorkspace node(address);
        require(RedisEditsAccess::cluster(node, nullptr), "The cluster writer didn't connect to a cluster node.");
        {
            Raw raw(address, true);
            raw.run({"SADD", "edits:{crate}:a", "one"});
            raw.run({"SET", "edits:other", "x"});
        }
        const auto stage = [&](Change draft) { return RedisEditsAccess::stage(node, std::move(draft), nullptr); };
        RedisEdits::Batch batch;
        auto add = make(Kind::setAdd, "edits:{crate}:a", "two");
        auto create = make(Kind::create, "edits:{crate}:b");
        create.type = "string";
        create.value = "b";
        auto other = make(Kind::stringSet, "edits:other");
        other.value = "y";
        require(!batch.add(stage(add), true) && !batch.add(stage(create), true) && batch.add(stage(other), true) == RedisEdits::slotRule,
            "The cluster batch didn't keep to one slot.");
        auto across = batch.changes;
        across.push_back(stage(other));
        expectApplyFailure(node, across, [](const std::string& m) {
            return m.find("one hash slot") != std::string::npos && m.find("Nothing was written") != std::string::npos;
        }, "A batch across slots");
        RedisEditsAccess::apply(node, batch.changes, nullptr);
        Raw raw(address, true);
        require(Raw::text(raw.run({"SCARD", "edits:{crate}:a"})) == "2" && Raw::text(raw.run({"GET", "edits:{crate}:b"})) == "b" &&
            Raw::text(raw.run({"GET", "edits:other"})) == "x", "The cluster batch wasn't written as staged.");
        bool refused = false;
        try { (void)stage(make(Kind::rename, "edits:{crate}:a", "edits:elsewhere")); }
        catch (const std::invalid_argument& error) { refused = std::string_view(error.what()).find("same hash slot") != std::string_view::npos; }
        require(refused, "A cross-slot rename was staged.");
    } catch (...) {
        clean();
        throw;
    }
    clean();
}

inline void run(const std::string& reader, const char* clusterReader) {
    const auto address = writer(reader);
    RedisWorkspace session(address);
    bool json = false;
    for (const auto& module : RedisWorkspace(reader).modules(nullptr).modules) json = json || module.name == "ReJSON";
    reset(address, json);
    const auto stage = [&](Change draft) { return RedisEditsAccess::stage(session, std::move(draft), nullptr); };
    const auto refusedStage = [&](Change draft, const std::string& expected) {
        try { (void)stage(draft); }
        catch (const std::invalid_argument& error) {
            require(std::string_view(error.what()).find(expected) != std::string_view::npos, std::string("Staging was refused with: ") + error.what());
            return;
        }
        require(false, "Staging " + RedisEdits::kindName(draft.kind) + " on " + draft.key + " was accepted.");
    };
    const auto text = [&](Kind kind, const std::string& key, const std::string& part, int64_t index) {
        return RedisEditsAccess::editText(session, kind, key, part, index, nullptr);
    };

    // Batch 1: an edit of every kind that keeps the key.
    RedisEdits::Batch batch;
    const auto add = [&](Change draft) {
        const auto kind = RedisEdits::kindName(draft.kind);
        require(!batch.add(stage(std::move(draft)), false), kind + " wasn't staged.");
    };
    const auto with = [](Change c, auto&& set) { set(c); return c; };
    require(text(Kind::stringSet, "edits:string", "", 0) == std::optional<std::string>("first draft") &&
        text(Kind::hashSet, "edits:hash", "state", 0) == std::optional<std::string>("received") &&
        text(Kind::listSet, "edits:list", "", 1) == std::optional<std::string>("Boise") &&
        text(Kind::zsetAdd, "edits:zset", "rush", 0) == std::optional<std::string>("2"), "The values the edit dialogs start from were wrong.");
    add(with(make(Kind::stringSet, "edits:string"), [](Change& c) { c.value = "second draft"; }));
    add(with(make(Kind::expire, "edits:string"), [](Change& c) { c.milliseconds = 600000; }));
    add(with(make(Kind::hashSet, "edits:hash", "state"), [](Change& c) { c.value = "shipped"; }));
    add(with(make(Kind::hashSet, "edits:hash", "carrier"), [](Change& c) { c.value = "Union Pacific"; }));
    add(make(Kind::hashDelete, "edits:hash", "destination"));
    add(with(make(Kind::listSet, "edits:list", "", 1), [](Change& c) { c.value = "Twin Falls"; }));
    add(with(make(Kind::listPushRight, "edits:list"), [](Change& c) { c.value = "Reno"; }));
    add(with(make(Kind::listPushLeft, "edits:list"), [](Change& c) { c.value = "Seattle"; }));
    add(make(Kind::setAdd, "edits:set", "frozen"));
    add(make(Kind::setRemove, "edits:set", "dry"));
    add(with(make(Kind::zsetAdd, "edits:zset", "rush"), [](Change& c) { c.score = "5"; }));
    add(with(make(Kind::zsetAdd, "edits:zset", "express"), [](Change& c) { c.score = "-inf"; }));
    add(make(Kind::zsetRemove, "edits:zset", "normal"));
    add(with(make(Kind::streamAdd, "edits:stream"), [](Change& c) { c.fields = {{"state", "shipped"}, {"by", "rail"}}; }));
    add(make(Kind::streamDelete, "edits:stream", "1-1"));
    add(make(Kind::persist, "edits:expiring"));
    if (json) {
        require(text(Kind::jsonSet, "edits:json", "$.name", 0) == std::optional<std::string>("\"Durango\""), "The JSON value to edit was read wrongly.");
        add(with(make(Kind::jsonSet, "edits:json", "$.name"), [](Change& c) { c.value = "\"Ouray\""; }));
        add(with(make(Kind::jsonSet, "edits:json", "$.route.to"), [](Change& c) { c.value = R"({"city":"Reno"})"; }));
        refusedStage(with(make(Kind::jsonSet, "edits:json", "$.nowhere.deeper"), [](Change& c) { c.value = "1"; }), "isn't an object");
        refusedStage(with(make(Kind::jsonSet, "edits:json", "$.name"), [](Change& c) { c.value = "{bad"; }), "isn't valid JSON");
    }
    const auto& changes = batch.changes;
    const auto commandsOf = [](const Change& c) { std::vector<std::string> out; for (const auto& command : RedisEdits::commands(c)) out.push_back(RedisEdits::show(command)); return out; };
    require(changes[0].before == "\"first draft\"" && RedisEdits::describe(changes[0]) == "Value: \"first draft\" → \"second draft\"" &&
        changes[2].before == "\"received\"" && changes[3].before == "(new field)" &&
        changes[5].before == "\"Boise\"" && changes[10].before == "2" && changes[11].before == "(new member)" &&
        changes[14].before.find("state = received") != std::string::npos && changes[15].before.starts_with("expires in") &&
        commandsOf(changes[2]) == std::vector<std::string>{R"(HSET "edits:hash" "state" "shipped")"} &&
        changes[0].original.type == "string" && changes[0].original.digest.size() == 64 && changes[0].caption(1) == "1. Set value · edits:string",
        "Staged changes were described wrongly: " + changes[14].before);
    // What can't be staged: a missing field or member, a list position past the end, a wrong type, a rename onto a key.
    refusedStage(make(Kind::hashDelete, "edits:hash", "nothing"), "has no field");
    refusedStage(make(Kind::setAdd, "edits:set", "cold"), "already a member");
    refusedStage(with(make(Kind::listSet, "edits:list", "", 3), [](Change& c) { c.value = "x"; }), "has no element 4");
    refusedStage(with(make(Kind::hashSet, "edits:string", "x"), [](Change& c) { c.value = "y"; }), "not a hash");
    refusedStage(with(make(Kind::zsetAdd, "edits:zset", "x"), [](Change& c) { c.score = "lots"; }), "isn't a score");
    refusedStage(make(Kind::rename, "edits:set", "edits:hash"), "already exists");
    refusedStage(with(make(Kind::create, "edits:hash"), [](Change& c) { c.type = "string"; c.value = "x"; }), "already exists");
    refusedStage(make(Kind::persist, "edits:hash"), "no expiration");
    refusedStage(with(make(Kind::stringSet, "edits:missing"), [](Change& c) { c.value = "x"; }), "doesn't exist");

    // The reader may stage but not apply: its apply is refused and writes nothing.
    {
        RedisWorkspace readOnly(reader);
        auto attempt = RedisEditsAccess::stage(readOnly, with(make(Kind::stringSet, "edits:string"), [](Change& c) { c.value = "reader"; }), nullptr);
        expectApplyFailure(readOnly, {attempt}, [](const std::string& m) {
            return m.starts_with("This account can't write edits:string") && m.find("Nothing was written") != std::string::npos;
        }, "The reader's apply");
    }
    RedisEditsAccess::apply(session, changes, nullptr);
    const auto stringRead = session.inspect("edits:string", "*", "0", nullptr);
    const auto expiring = session.inspect("edits:expiring", "*", "0", nullptr);
    require(stringRead.entries.at(0).value == "second draft" && stringRead.ttl > 590000 && stringRead.ttl <= 600000 && expiring.ttl == -1,
        "The string or TTL edits weren't written.");
    std::vector<std::string> members;
    for (const auto& member : entries(session, "edits:set")) members.push_back(member.substr(member.find('=') + 1));
    require(sorted(entries(session, "edits:hash")) == std::vector<std::string>{"carrier=Union Pacific", "state=shipped"} &&
        entries(session, "edits:list") == std::vector<std::string>{"1=Seattle", "2=Portland", "3=Twin Falls", "4=Ogden", "5=Reno"} &&
        sorted(members) == std::vector<std::string>{"cold", "frozen"} &&
        entries(session, "edits:zset") == std::vector<std::string>{"express=-inf", "rush=5"},
        "Hash, list, set or sorted set edits weren't written.");
    const auto stream = session.inspect("edits:stream", "*", "0", nullptr);
    require(stream.count == 1 && stream.entries.at(0).value == "state = shipped · by = rail", "The stream edits weren't written.");
    if (json) {
        const auto document = entries(session, "edits:json");
        const auto has = [&](const std::string& value) { return std::ranges::find(document, value) != document.end(); };
        require(has("$.name=\"Ouray\"") && has("$.route.to.city=\"Reno\"") && has("$.route.from=\"Boise\""), "The JSON edits weren't written.");
    }

    // A conflict: someone else changes a staged key before apply. Nothing is written, and the other write stays.
    std::vector<Change> conflicting{
        stage(with(make(Kind::hashSet, "edits:hash", "state"), [](Change& c) { c.value = "lost"; })),
        stage(with(make(Kind::stringSet, "edits:string"), [](Change& c) { c.value = "ours"; }))};
    {
        Raw raw(address, false);
        require(raw.run({"SET", "edits:string", "theirs", "KEEPTTL"})->type != REDIS_REPLY_ERROR, "The concurrent write failed.");
    }
    expectApplyFailure(session, conflicting, [](const std::string& m) {
        return m.starts_with("edits:string changed after the change was staged") && m.find("Nothing was written") != std::string::npos;
    }, "A conflicting batch");
    {
        Raw raw(address, false);
        require(Raw::text(raw.run({"GET", "edits:string"})) == "theirs" && Raw::text(raw.run({"HGET", "edits:hash", "state"})) == "shipped",
            "A conflicting batch wrote something.");
    }
    // A key that is deleted and recreated as another type is a conflict too.
    const auto retyped = stage(make(Kind::setAdd, "edits:set", "late"));
    {
        Raw raw(address, false);
        raw.run({"DEL", "edits:set"});
        raw.run({"RPUSH", "edits:set", "now a list"});
    }
    expectApplyFailure(session, {retyped}, [](const std::string& m) {
        return m.find("it was a set when staged and is a list now") != std::string::npos;
    }, "A change to a retyped key");

    // Batch 2: remove a list element by position, rename, delete, and create a key of each type.
    RedisEdits::Batch second;
    const auto add2 = [&](Change draft) {
        const auto kind = RedisEdits::kindName(draft.kind, draft.type);
        require(!second.add(stage(std::move(draft)), false), kind + " wasn't staged in the second batch.");
    };
    const auto created = [&](const char* key, const char* type, auto&& set) {
        auto c = make(Kind::create, key);
        c.type = type;
        set(c);
        add2(std::move(c));
    };
    add2(make(Kind::listRemove, "edits:list", "", 2));
    add2(make(Kind::rename, "edits:hash", "edits:renamed"));
    add2(make(Kind::remove, "edits:zset"));
    created("edits:new:string", "string", [](Change& c) { c.value = "hello"; });
    created("edits:new:hash", "hash", [](Change& c) { c.part = "a"; c.value = "1"; });
    created("edits:new:list", "list", [](Change& c) { c.value = "first"; });
    created("edits:new:set", "set", [](Change& c) { c.part = "one"; });
    created("edits:new:zset", "zset", [](Change& c) { c.part = "one"; c.score = "1.5"; });
    created("edits:new:stream", "stream", [](Change& c) { c.fields = {{"state", "new"}}; });
    if (json) created("edits:new:json", "ReJSON-RL", [](Change& c) { c.value = R"({"fresh":true})"; });
    require(second.changes[0].before == "\"Twin Falls\"" && second.changes[1].destination == RedisEdits::KeyState{} &&
        commandsOf(second.changes[1]) == std::vector<std::string>{R"(RENAME "edits:hash" "edits:renamed")"},
        "The second batch was staged wrongly.");
    RedisEditsAccess::apply(session, second.changes, nullptr);
    const auto type = [&](const char* key) { return session.inspect(key, "*", "0", nullptr).type; };
    require(entries(session, "edits:list") == std::vector<std::string>{"1=Seattle", "2=Portland", "3=Ogden", "4=Reno"} &&
        type("edits:hash") == "none" &&
        sorted(entries(session, "edits:renamed")) == std::vector<std::string>{"carrier=Union Pacific", "state=shipped"} &&
        type("edits:zset") == "none" &&
        entries(session, "edits:new:string") == std::vector<std::string>{"Value=hello"} && entries(session, "edits:new:hash") == std::vector<std::string>{"a=1"} &&
        entries(session, "edits:new:list") == std::vector<std::string>{"1=first"} && entries(session, "edits:new:zset") == std::vector<std::string>{"one=1.5"} &&
        type("edits:new:set") == "set" && session.inspect("edits:new:stream", "*", "0", nullptr).count == 1 &&
        (!json || type("edits:new:json") == "ReJSON-RL"),
        "The second batch wasn't written.");
    // Outside edits:* the writer can't write (a change the reader staged there is refused).
    {
        RedisWorkspace browsing(reader);
        auto outside = RedisEditsAccess::stage(browsing, with(make(Kind::stringSet, "shipment:summary"), [](Change& c) { c.value = "changed"; }), nullptr);
        expectApplyFailure(session, {outside}, [](const std::string& m) { return m.starts_with("This account can't write shipment:summary"); },
            "The writer's write outside edits:*");
    }
    reset(address, json);
    if (clusterReader) cluster(clusterReader);
}

}  // namespace RedisEditChecks
