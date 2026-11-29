// Self-check helpers used by `dbcowboy --check`. Included inside main.cpp's anonymous namespace.
void checkCredentialCommit(const std::string& directory, const SavedConnection& profile) {
    WorkspaceStore store(directory + "/credential-fixture");
    store.saveProfiles({profile});
    const auto blocked = directory + "/blocked-credential-fixture";
    if (!g_file_set_contents(blocked.c_str(), "", 0, nullptr))
        throw std::runtime_error("Could not prepare the blocked profile store fixture.");
    auto replacement = profile;
    replacement.sshSecretId = "0615a7ff-a2f3-4583-bb9f-a183ac1aaff4";
    const auto oldKeys = profile.credentialKeys();
    auto available = oldKeys;
    auto write = [&](const auto& key, const auto&) { available.push_back(key); };
    auto remove = [&](const auto& key) { std::erase(available, key); };
    bool failedWrite = false;
    try {
        WorkspaceStore(blocked).saveProfiles({replacement}, {{replacement.sshSecretKey(), "new fixture secret"}},
            oldKeys, write, remove);
    } catch (const std::runtime_error&) { failedWrite = true; }
    if (!failedWrite || available != oldKeys || store.profiles().at(0).credentialKeys() != oldKeys)
        throw std::runtime_error("A rejected profile write changed the previously saved credentials.");
    const auto removed = store.saveProfiles({replacement}, {{replacement.sshSecretKey(), "new fixture secret"}},
        oldKeys, write, [&](const auto& key) {
            if (store.profiles().at(0).sshSecretKey() == replacement.sshSecretKey()) remove(key);
        });
    if (!removed || available != replacement.credentialKeys())
        throw std::runtime_error("Credential rotation did not preserve referenced keys and retire the old SSH secret.");
    const auto cleared = store.saveProfiles({}, {}, replacement.credentialKeys(), write, [&](const auto& key) {
        if (key == profile.passwordKey()) throw std::runtime_error("Fixture keyring is locked.");
        remove(key);
    });
    if (cleared || !store.profiles().empty() || available != std::vector{profile.passwordKey()})
        throw std::runtime_error("A credential cleanup failure rolled back a committed profile removal.");
}

void checkWorkspace() {
    GError* error = nullptr;
    std::unique_ptr<char, decltype(&g_free)> path(g_dir_make_tmp("dbcowboy-store-XXXXXX", &error), g_free);
    if (!path) {
        std::string message = error->message;
        g_error_free(error);
        throw std::runtime_error(message);
    }
    struct Cleanup {
        const char* path;
        ~Cleanup() {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    } fixture{path.get()};
    WorkspaceStore store(path.get());
    if (store.windowPlacement() != WindowPlacement{})
        throw std::runtime_error("A new workspace did not open with the default window placement.");
    const WindowPlacement resized{1220, 810, true};
    store.saveWindowPlacement(resized);
    store.saveWindowPlacement({0, 810, false});
    if (WorkspaceStore(path.get()).windowPlacement() != resized)
        throw std::runtime_error("Window placement did not persist or was replaced by an invalid size.");
    if (store.appearance() != WorkspaceAppearance::system)
        throw std::runtime_error("A workspace with no appearance preference must follow the system.");
    for (size_t index = 0; index < appearanceKeys.size(); ++index) {
        const auto choice = static_cast<WorkspaceAppearance>(index);
        store.saveAppearance(choice);
        if (WorkspaceStore(path.get()).appearance() != choice)
            throw std::runtime_error("The appearance preference did not persist.");
    }
    // The retired palettes (Blueprint, Canyon Clay, Midnight Transit) read back as System.
    for (const auto* retired : {"blueprint", "canyon-clay", "midnight-transit"}) {
        const auto file = std::string(path.get()) + "/appearance.ini";
        const auto contents = std::string("[Appearance]\nmode=") + retired + "\n";
        if (!g_file_set_contents(file.c_str(), contents.c_str(), -1, nullptr) ||
            WorkspaceStore(path.get()).appearance() != WorkspaceAppearance::system)
            throw std::runtime_error("A retired appearance choice did not fall back to System.");
    }
    auto safe = Database::savedAddress("postgresql://cowboy:fixture-secret@localhost:5432/outfitters?sslmode=verify-full");
    SavedConnection first{"5e879c4e-0ae6-4fe3-8d1f-d3eb155f1f61", "Lab", safe, true, true};
    first.ssh = SshSettings{"bastion.example", "cowboy", "/tmp/fixture-key", "dbcowboy ssh-ed25519 fixture-key", 2222, true};
    first.favorite = true;
    first.tag = "Ångström";
    first.lastConnected = 123;
    first.passwordId = "55af7867-6018-4b19-8b17-fcb0c25cabba";
    first.sshSecretId = "cf947768-64e8-4b1b-ac13-fa07a41f2ca2";
    first.startsReadOnly = false;
    SavedConnection second{"5e879c4e-0ae6-4fe3-8d1f-d3eb155f1f62", "Another", safe};
    second.lastConnected = 456;
    store.saveProfiles({first, second});
    checkCredentialCommit(path.get(), first);
    VectorInvestigation savedVector{"d965fe44-9350-4726-9483-347deb350ef1", "Investigation 雪", "public", "records", "embedding", "[null,null,\"fixture\"]", "Filter 雪", 3, 1,
        VectorBookmark{{"id", "tenant"}, "[14, \"hello\"]"}, VectorBookmark{{"id", "tenant"}, "[20, \"hello\"]"}, false, "linked:title", "row:category",
        VectorRankedSearch{VectorBookmark{{"id", "tenant"}, "[26, \"hello\"]"}, "[null,null,\"fixture\"]", "Ranked 雪", 1}};
    store.saveVectorInvestigations(first.id, {savedVector, {savedVector}});
    ResultChart::Definition chart;
    chart.id = "6ba7b810-9dad-41d1-80b4-00c04fd430c8";
    chart.resultSet = 1;
    chart.kind = ResultChart::Kind::line;
    chart.axis = ResultChart::Axis::time;
    chart.category = ResultChart::ColumnRef{"day"};
    chart.measures = {{"Value", 1}};
    chart.title = "Shipments 雪";
    chart.unit = "USD";
    chart.palette = ResultChart::Palette::ocean;
    chart.legend = false;
    const RelationBookmark previous{"Route.Archive", "Zone.雪", RelationSection::indexes};
    store.saveWorkspace(first.id, {{{"Query 2", "SELECT '雪';\n", true, {chart}}}, 0, 3,
        {{"SELECT 1", false, 1800000, 1, 38}, {"SELECT 2", true}}, previous});
    store.saveWorkspace("", {{{"Scratch", "SELECT 5"}}, 0, 2, {{"SELECT 5", false}}});
    store.saveQueryLibrary({{{"Shipments", "select * from shipments"}}, {{"Closed tab", "SELECT 9", true, {chart}}}});
    WorkspaceStore reopened(path.get());
    auto profiles = reopened.profiles();
    const auto copy = ConnectionLibrary::duplicate(first);
    auto changedBastion = first.ssh;
    changedBastion->hostKey.clear();
    auto session = first;
    session.setPasswordPolicy(ProfilePasswordPolicy::session);
    SessionProfilePasswords sessionPasswords;
    sessionPasswords.remember("fixture-password", session, session.address, session.ssh);
    auto renamed = session;
    renamed.name = "Renamed";
    auto relocated = session;
    relocated.address += "&application_name=changed";
    if (sessionPasswords.password(&renamed, renamed.address, renamed.ssh) != "fixture-password" ||
        !sessionPasswords.password(&relocated, relocated.address, relocated.ssh).empty() ||
        !sessionPasswords.password(&session, session.address, changedBastion).empty() ||
        !sessionPasswords.password(&first, first.address, first.ssh).empty() ||
        ConnectionLibrary::duplicate(session).passwordPolicy() != ProfilePasswordPolicy::ask)
        throw std::runtime_error("Session passwords escaped the original connection profile or route.");
    sessionPasswords.remove(session.id);
    auto sessionInStore = second;
    sessionInStore.setPasswordPolicy(ProfilePasswordPolicy::session);
    store.saveProfiles({first, sessionInStore});
    const auto restoredSession = reopened.profiles().back();
    if (!sessionPasswords.password(&session, session.address, session.ssh).empty() ||
        restoredSession.passwordPolicy() != ProfilePasswordPolicy::session || restoredSession.rememberPassword ||
        !SessionProfilePasswords{}.password(&restoredSession, restoredSession.address, restoredSession.ssh).empty())
        throw std::runtime_error("Session password policy or removal did not round-trip safely.");
    if (profiles.size() != 2 || !profiles.front().favorite || profiles.front().tag != first.tag ||
        profiles.front().lastConnected != 123 || profiles.back().lastConnected != 456 ||
        copy.id == first.id || copy.name != "Lab copy" || copy.favorite || copy.lastConnected ||
        copy.passwordKey() != copy.id || profiles.front().passwordKey() != first.passwordId ||
        profiles.back().passwordKey() != second.id ||
        copy.sshSecretKey() != copy.id + ":ssh" || profiles.front().sshSecretKey() != first.sshSecretId + ":ssh" ||
        profiles.back().sshSecretKey() != second.id + ":ssh" || !copy.usesRouteOf(first) || second.usesRouteOf(first) ||
        first.acceptsRoute(changedBastion) || !profiles.front().allowsReviewedWrites(first.ssh) ||
        profiles.front().allowsReviewedWrites(changedBastion) || profiles.back().allowsReviewedWrites(std::nullopt) ||
        copy.rememberPassword || !copy.ssh || copy.ssh->rememberSecret ||
        ConnectionLibrary::ordered({second, first}) != std::vector<size_t>{1, 0} ||
        ConnectionLibrary::ordered(profiles, "ång outfitters") != std::vector<size_t>{0} ||
        Database::profileEndpoint("postgresql://cowboy:fixture-secret@localhost/outfitters").find("fixture-secret") != std::string::npos)
        throw std::runtime_error("Connection library ordering, filtering, or duplication did not match.");
    auto vectors = reopened.vectorInvestigations(first.id);
    auto unrelatedVectors = reopened.vectorInvestigations(second.id);
    if (vectors.last != savedVector || vectors.saved != std::vector<VectorInvestigation>{savedVector} ||
        unrelatedVectors.last || !unrelatedVectors.saved.empty()) throw std::runtime_error("Saved vector investigations did not stay with their profile.");
    auto workspace = reopened.workspace(first.id);
    auto scratch = reopened.workspace("");
    auto library = reopened.queryLibrary();
    if (profiles.size() != 2 || profiles.front().id != first.id || !profiles.front().production || profiles.back().production ||
            !profiles.front().rememberPassword || profiles.back().rememberPassword || !Database::urlPassword(safe).empty() ||
            !profiles.front().ssh || profiles.front().ssh->host != "bastion.example" || profiles.front().ssh->port != 2222 ||
            !profiles.front().ssh->rememberSecret || profiles.back().ssh ||
            Database::urlPassword("postgresql://cowboy:fixture%21secret@localhost/outfitters") != "fixture!secret" ||
            safe.find("fixture-secret") != std::string::npos || safe.find("sslmode=verify-full") == std::string::npos ||
            !workspace || workspace->nextTitle != 3 || workspace->drafts.size() != 1 ||
            workspace->drafts.front().sql != "SELECT '雪';\n" || !workspace->drafts.front().favorite ||
            workspace->drafts.front().charts != std::vector{chart} ||
            workspace->lastRelation != previous || !scratch || scratch->lastRelation ||
            workspace->preferredOutput() != WorkspaceOutput::table || scratch->preferredOutput() != WorkspaceOutput::query ||
            chart.measures.front().index({"Value", "day", "Value"}) != 2 ||
            chart.measures.front().index({"Value", "day"}) != std::string::npos ||
            workspace->history.size() != 2 || workspace->history.front().sql != "SELECT 1" ||
            workspace->history.front().rows != 1 || workspace->history.front().timestamp != 1800000 ||
            workspace->history.front().elapsedMilliseconds != 38 || workspace->history.back().elapsedMilliseconds ||
            workspace->history.back().rows != -1 || workspace->history.back().timestamp != 0 ||
            reopened.workspace(second.id) || scratch->drafts.size() != 1 ||
            scratch->drafts.front().sql != "SELECT 5" || library.snippets.size() != 1 ||
            library.snippets.front().title != "Shipments" || library.closed.size() != 1 ||
            library.closed.front().title != "Closed tab" || !library.closed.front().favorite ||
            library.closed.front().charts != std::vector{chart})
        throw std::runtime_error("Saved connection or SQL workspace did not round-trip.");
    const auto scratchHistory = reopened.otherQueryHistories(first.id);
    const auto profileHistory = reopened.otherQueryHistories("");
    if (scratchHistory.size() != 1 || !scratchHistory.front().profileId.empty() ||
        scratchHistory.front().entries.front().sql != "SELECT 5" ||
        profileHistory.size() != 1 || profileHistory.front().profileId != first.id)
        throw std::runtime_error("Cross-connection history lost its workspace scope.");
    store.clearStoredQueryHistory(first.id);
    auto cleared = reopened.workspace(first.id);
    auto untouched = reopened.workspace("");
    if (!cleared || !cleared->history.empty() || cleared->drafts.front().sql != "SELECT '雪';\n" ||
        !untouched || untouched->history.size() != 1 || !reopened.otherQueryHistories("").empty())
        throw std::runtime_error("Clearing query history did not preserve drafts and other workspaces.");
    for (auto output : {WorkspaceOutput::query, WorkspaceOutput::table, WorkspaceOutput::activity, WorkspaceOutput::vectorLab}) {
        cleared->lastOutput = output;
        store.saveWorkspace(first.id, *cleared);
        const auto saved = reopened.workspace(first.id);
        if (!saved || saved->preferredOutput() != output || saved->lastRelation != previous)
            throw std::runtime_error("Remembering the workspace destination lost the saved table bookmark.");
    }
}

void checkProfilePasswords(const std::string& uri, const std::string& password) {
    std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free), other(g_uuid_string_random(), g_free);
    try {
        ProfilePasswords::write(id.get(), "fixture-雪-previous");
        if (ProfilePasswords::read(id.get()) != "fixture-雪-previous" || ProfilePasswords::read(other.get()))
            throw std::runtime_error("Desktop keyring lookup or profile isolation failed.");
        ProfilePasswords::write(id.get(), password);
        auto updated = ProfilePasswords::read(id.get());
        const auto address = Database::savedAddress(uri);
        if (updated != password || Workspace::profileCredential(address, "explicit-override", id.get()) != "explicit-override" ||
            Database(address, Workspace::profileCredential(address, "", id.get())).query("SELECT 1").rows !=
            std::vector<std::vector<std::string>>{{"1"}})
            throw std::runtime_error("The updated desktop keyring credential did not connect to PostgreSQL.");
        ProfilePasswords::remove(id.get());
        ProfilePasswords::remove(id.get());
        if (ProfilePasswords::read(id.get())) throw std::runtime_error("Desktop keyring password removal failed.");
        try {
            Workspace::profileCredential(address, "", id.get());
            throw std::runtime_error("A missing remembered password was accepted.");
        } catch (const std::runtime_error& error) {
            if (std::string_view(error.what()).find("keyring item is missing") == std::string_view::npos) throw;
        }
    } catch (...) {
        try { ProfilePasswords::remove(id.get()); } catch (const std::exception&) {}
        throw;
    }
}

void checkRestrictedDiscovery(const std::string& uri) {
    const auto base = Database::savedAddress(uri);
    auto fields = Database::connectionFields(base);
    const std::string credential = "cowboy-discovery-fixture";
    fields.user = "dbcowboy_restricted";
    const auto address = Database::connectionAddress(fields, base);
    auto restricted = Database(address, credential);
    fields.user = "dbcowboy_empty";
    auto empty = Database(Database::connectionAddress(fields, base), credential);
    const auto catalogue = restricted.query(Database::catalogue, 2000);
    const auto overview = restricted.query(Database::overview, 1);
    const auto emptyOverview = empty.query(Database::overview, 1);
    const auto insights = restricted.homeSnapshot();
    const auto emptyInsights = empty.homeSnapshot();
    const auto vectorFixture = g_strcmp0(g_getenv("DBCOWBOY_TEST_VECTOR"), "1") == 0;
    std::vector<std::pair<std::string, std::string>> expectedRelations{{"cowboy_visible", "child"},
        {"cowboy_visible", "column_only"}, {"cowboy_visible", "parent"}}, expectedLimitedRelations;
    if (vectorFixture) {
        expectedRelations.emplace_back("public", "dbcowboy_vector_lab");
        expectedLimitedRelations.emplace_back("public", "dbcowboy_vector_lab");
    }
    const auto names = [](const Result& result) {
        std::vector<std::pair<std::string, std::string>> listed;
        for (const auto& row : result.rows) listed.emplace_back(row[0], row[1]);
        return listed;
    };
    if (names(catalogue) != expectedRelations || names(empty.query(Database::catalogue, 2)) != expectedLimitedRelations ||
        empty.query("SELECT current_user", 1).rows !=
        std::vector<std::vector<std::string>>{{"dbcowboy_empty"}} ||
        overview.rows.front()[3] != std::to_string(expectedRelations.size()) ||
        emptyOverview.rows.front()[3] != std::to_string(expectedLimitedRelations.size()) ||
        !insights.largest || insights.largest->rows.size() != 2 || !insights.idle || !insights.extensions ||
        !emptyInsights.largest || !emptyInsights.largest->rows.empty())
        throw std::runtime_error("A restricted role lost its usable session or discovered unreadable tables.");
    const auto completions = restricted.completions("discovery");
    if (completions.rows.size() != 1 || completions.rows.front()[0] != "cowboy_visible.column_only.discovery_hint" ||
        !restricted.completions("withheld").rows.empty() ||
        !restricted.completions("withheld", "column_only").rows.empty())
        throw std::runtime_error("Restricted SQL completion did not honor column grants.");
    const Relation columnOnly{"cowboy_visible", "column_only"};
    const auto projection = restricted.browse(columnOnly);
    const auto columnMetadata = restricted.inspect(columnOnly, RelationSection::columns);
    const auto draft = Database::tableDraft(columnOnly, restricted.readableProjection(columnOnly));
    if (!projection.partialProjection || projection.columns != std::vector<std::string>{"discovery_hint"} ||
        projection.rows != std::vector<std::vector<std::string>>{{"available"}} || !projection.primaryKey.empty() ||
        !projection.snapshots.empty() || projection.rowEditAccess != RowEditAccess{false, false, false} ||
        columnMetadata.rows.size() != 1 || columnMetadata.rows[0][0] != "discovery_hint" ||
        restricted.query(draft).rows != projection.rows)
        throw std::runtime_error("Column-only table browsing did not match the connected role's read grants.");
    const Relation child{"cowboy_visible", "child"};
    const auto browsed = restricted.browse(child);
    const auto readOnly = restricted.browse({"cowboy_visible", "parent"});
    const auto fieldsForUpdate = restricted.editableColumns(child, false);
    if (browsed.rowEditAccess != RowEditAccess{true, true, false} ||
        readOnly.rowEditAccess != RowEditAccess{false, false, false} ||
        fieldsForUpdate.size() != 1 || fieldsForUpdate.front().name != "visible_id")
        throw std::runtime_error("Row-edit controls or fields did not reflect the connected role's PostgreSQL grants.");
    const auto graph = restricted.relationshipGraph(child, true);
    const auto keys = restricted.inspect(child, RelationSection::foreignKeys);
    const auto drafts = restricted.referenceDrafts(child, R"({"visible_id":"1","hidden_id":"99"})");
    const auto visible = [](const Result& value) { return value.rows.size() == 1 && value.rows.front()[0] == "visible_link"; };
    if (browsed.rows.size() != 1 || browsed.rows.front()[0] != "10" ||
        !visible(graph) || !visible(keys) || !visible(drafts))
        throw std::runtime_error("Restricted table discovery showed a relationship to an inaccessible schema.");
    if (g_strcmp0(g_getenv("DBCOWBOY_TEST_VECTOR"), "1") == 0) {
        const auto vectors = restricted.vectorInventory();
        const auto footprint = restricted.extensionFootprint("vector");
        if (footprint.columns.rows.size() != 1 || footprint.columns.rows.front()[0] != "public.dbcowboy_vector_lab" ||
            footprint.columns.rows.front()[1] != "embedding" || !footprint.indexes.rows.empty())
            throw std::runtime_error("The extension footprint exposed unreadable vector columns or indexes.");
        if (vectors.size() != 1 || vectors.front().column != "embedding" || !empty.vectorInventory().empty() ||
            overview.rows.front()[4] != "1" || emptyOverview.rows.front()[4] != "0")
            throw std::runtime_error("Vector discovery failed to honor read access to the column and type.");
        const auto sample = Database(address, credential).vectorInspect(vectors.front(), "", "", nullptr, "row:model");
        if (sample.rows.rows.empty() || !sample.appliedLabel.empty() || sample.labels.size() != 2 ||
            sample.labels[0].first != "row:id" || sample.labels[1].first != "row:label")
            throw std::runtime_error("Vector Lab did not preserve a column-scoped sample and its label permissions.");
    }
}

void checkConnectionImport() {
    const auto uri = Database::importConnection("POSTGRESQL://crew:fixture%3Bsecret@db.example/ledger?"
        "sslmode=verify-full&sslrootcert=%2Ftmp%2Fca.pem&channel_binding=prefer");
    const auto keyword = Database::importConnection("host=db.example user=crew dbname='Sales Data' password='part;two' "
        "sslcert='/tmp/client cert.pem'");
    const auto dotnet = Database::importConnection(R"(Host=db.example;Database="Sales Data";User ID=crew;Password="a;""b";SSL Mode=VerifyFull;SSL Certificate=/tmp/client.pem;SSL Key=/tmp/key.pem)");
    const auto parsed = Database::connectionFields(dotnet.address);
    if (uri.password != "fixture;secret" || !Database::urlPassword(uri.address).empty() ||
        uri.address.find("channel_binding=prefer") == std::string::npos || keyword.password != "part;two" ||
        Database::connectionFields(keyword.address).clientCertificate != "/tmp/client cert.pem" ||
        parsed.database != "Sales Data" || parsed.sslMode != "verify-full" || dotnet.password != "a;\"b" ||
        parsed.clientCertificate != "/tmp/client.pem" || parsed.clientKey != "/tmp/key.pem")
        throw std::runtime_error("Connection import lost a field or exposed a password.");
    auto edited = Database::connectionFields(uri.address);
    edited.rootCertificate.clear();
    const auto copied = Database::connectionAddress(edited, uri.address);
    if (copied.find("sslrootcert=") != std::string::npos || copied.find("channel_binding=prefer") == std::string::npos)
        throw std::runtime_error("Clearing a certificate changed an unrelated connection option.");
    for (auto malformed : {R"(host=localhost;password="unterminated)", "host=localhost password=hidden;Pool=true"}) {
        try {
            Database::importConnection(malformed);
            throw std::runtime_error("A malformed connection string was imported.");
        } catch (const std::runtime_error& error) {
            if (std::string_view(error.what()) != "The PostgreSQL connection string is invalid.") throw;
        }
    }
    const auto root = g_getenv("DBCOWBOY_TEST_SSH_CERTIFICATE");
    const auto cert = g_getenv("DBCOWBOY_TEST_TLS_CERT");
    const auto key = g_getenv("DBCOWBOY_TEST_TLS_KEY");
    if (root && cert && key) {
        const auto imported = Database::importConnection(std::string("host=dbcowboy-postgres.test hostaddr=127.0.0.1 user=postgres ") +
            "password=cowboy-fixture sslmode=verify-full sslrootcert='" + root + "' sslcert='" + cert + "' sslkey='" + key + "'");
        const auto result = Database(imported.address, imported.password).query(
            "SELECT client_dn FROM pg_catalog.pg_stat_ssl WHERE pid = pg_catalog.pg_backend_pid()");
        if (result.rows.empty() || result.rows.front().front().find("CN=dbcowboy-fixture-client") == std::string::npos)
            throw std::runtime_error("The imported TLS client certificate was not presented to PostgreSQL.");
    }
}

void checkSshTunnel(const std::string& uri) {
    auto env = [](const char* name) {
        const auto value = g_getenv(name);
        if (!value || !*value) throw std::runtime_error(std::string("Missing SSH fixture setting ") + name);
        return std::string(value);
    };
    SshSettings settings{"127.0.0.1", env("DBCOWBOY_TEST_SSH_USER"), {}, {}, std::stoi(env("DBCOWBOY_TEST_SSH_PORT"))};
    const auto secret = env("DBCOWBOY_TEST_SSH_PASSWORD");
    const auto certificate = env("DBCOWBOY_TEST_SSH_CERTIFICATE");
    const auto fixture = "postgresql:///?host=dbcowboy-postgres.test&hostaddr=127.0.0.1&port=" +
        std::to_string(Database::tunnelTarget(uri).port) + "&user=postgres&dbname=postgres&sslmode=verify-full&sslrootcert=" + certificate;
    const auto credential = Database::urlPassword(uri);
    try {
        Workspace::connectTransport(fixture, settings, secret, "");
        throw std::logic_error("OpenSSH connected to a bastion whose host key was never verified.");
    } catch (const std::runtime_error& error) {
        if (std::string_view(error.what()).find("Verify the SSH server's host key") == std::string_view::npos) throw;
    }
    const auto probe = SshHostKeys::probe(settings.host, settings.port);
    if (probe.listedByUser || !probe.fingerprint.hash.starts_with("SHA256:") || probe.fingerprint.type != "ED25519")
        throw std::runtime_error("The SSH fixture's host key was not fetched and fingerprinted for confirmation.");
    settings.hostKey = probe.key.recorded();
    auto first = Workspace::connectTransport(fixture, settings, secret, "");
    auto verify = [&](const auto& transport) {
        const auto result = Database(transport.address, credential).query(
            "SELECT current_setting('transaction_read_only'), (SELECT ssl FROM pg_stat_ssl WHERE pid=pg_backend_pid())");
        if (result.rows != std::vector<std::vector<std::string>>{{"on", "t"}} ||
            !Database::probeConnection(transport.address, credential, [] { return false; }).ends_with(" · TLS on"))
            throw std::runtime_error("The SSH fixture did not preserve PostgreSQL TLS and the read-only default.");
    };
    verify(first);
    settings.hostKey = first.settings->hostKey;
    first.tunnel.reset();
    if (g_strcmp0(g_getenv("DBCOWBOY_TEST_KEYRING"), "1") == 0) {
        std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free);
        const std::string sshAccount = std::string(id.get()) + ":ssh";
        try {
            ProfilePasswords::write(sshAccount, secret);
            verify(Workspace::connectTransport(fixture, settings, "", id.get()));
            ProfilePasswords::remove(sshAccount);
        } catch (...) {
            try { ProfilePasswords::remove(sshAccount); } catch (...) {}
            throw;
        }
    }
    auto key = settings;
    key.keyFile = env("DBCOWBOY_TEST_SSH_KEY_FILE");
    verify(Workspace::connectTransport(fixture, key, env("DBCOWBOY_TEST_SSH_KEY_PASSPHRASE"), ""));
    auto wrong = settings;
    wrong.hostKey = env("DBCOWBOY_TEST_SSH_WRONG_HOST_KEY");
    try {
        Workspace::connectTransport(fixture, wrong, secret, "");
        throw std::runtime_error("OpenSSH accepted a changed bastion key.");
    } catch (const std::runtime_error& error) {
        if (std::string_view(error.what()).find("HOST IDENTIFICATION HAS CHANGED") == std::string_view::npos) throw;
    }
    auto badName = fixture;
    badName.replace(badName.find("dbcowboy-postgres.test"), std::string_view("dbcowboy-postgres.test").size(), "wrong-postgres.test");
    try {
        verify(Workspace::connectTransport(badName, settings, secret, ""));
        throw std::runtime_error("PostgreSQL accepted a mismatched TLS hostname through SSH.");
    } catch (const std::runtime_error& error) {
        if (std::string_view(error.what()).find("does not match host name") == std::string_view::npos) throw;
    }
}

void checkRowEditor(const std::string& uri) {
    const Relation table{"public", "row_editor_fixture"};
    const auto columns = Database(uri).editableColumns(table, true);
    std::vector<std::string> names;
    for (const auto& column : columns) names.push_back(column.name);
    if (names != std::vector<std::string>{"label", "payload", "keywords", "condition", "reference_table"} ||
        !columns[0].hasDefault || columns[0].nullable || !columns[1].nullable)
        throw std::runtime_error("The row editor did not respect generated columns, defaults, or nullability.");
    const std::string phrase = "Keep 'quotes'\nand newlines";
    Database::apply(uri, "", {
        {table, ChangeKind::insert, {}, {}, std::vector<RowFieldValue>{}},
        {table, ChangeKind::insert, {}, {}, std::vector<RowFieldValue>{{"label", phrase}, {"payload", "null"},
            {"keywords", R"({"north west","quoted value"})"}, {"condition", "on hold"}}}
    });
    const auto inserted = Database(uri).browse(table);
    if (inserted.rows.size() != 2 || inserted.rows[0][1] != "Default label" || !inserted.isNull(0, 2) ||
        inserted.rows[1][1] != phrase || inserted.rows[1][2] != "null" || inserted.isNull(1, 2) ||
        inserted.rows[1][3] != R"({"north west","quoted value"})" || inserted.rows[1][4] != "on hold")
        throw std::runtime_error("Typed insert changed PostgreSQL values, defaults, or SQL NULL.");
    const auto captured = [](const Result& result, size_t row) {
        std::vector<RowFieldValue> fields;
        for (size_t column = 0; column < result.columns.size(); ++column)
            fields.push_back({result.columns[column], result.isNull(row, column) ?
                std::nullopt : std::optional(result.rows[row][column])});
        return fields;
    };
    const auto before = captured(inserted, 1);
    Database::apply(uri, "", {{table, ChangeKind::update, inserted.snapshots[1], {},
        std::vector<RowFieldValue>{{"payload", std::nullopt}}, before}});
    try {
        Database::apply(uri, "", {{table, ChangeKind::update, inserted.snapshots[1], {},
            std::vector<RowFieldValue>{{"label", "Stale"}}, before}});
        throw std::runtime_error("A change from JSON null to SQL NULL was missed.");
    } catch (const std::runtime_error& error) {
        if (std::string(error.what()).find("batch was rolled back") == std::string::npos) throw;
    }
    const auto afterNull = Database(uri).browse(table);
    Database::apply(uri, "", {{table, ChangeKind::update, afterNull.snapshots[1], {},
        std::vector<RowFieldValue>{{"label", ""}}, captured(afterNull, 1)}});
    const auto edited = Database(uri).browse(table);
    if (!edited.rows[1][1].empty() || edited.isNull(1, 1) || !edited.isNull(1, 2) || edited.rows[1][4] != "on hold")
        throw std::runtime_error("Typed update did not distinguish SQL NULL from an empty value.");
    const RowChange firstDelete{table, ChangeKind::remove, inserted.snapshots[0], {}, std::nullopt, captured(inserted, 0)};
    const RowChange staleDelete{table, ChangeKind::remove, inserted.snapshots[1], {}, std::nullopt, before};
    try {
        Database::apply(uri, "", {firstDelete, staleDelete});
        throw std::runtime_error("A stale deletion did not abort the multi-row batch.");
    } catch (const std::runtime_error& error) {
        if (std::string(error.what()).find("batch was rolled back") == std::string::npos) throw;
    }
    if (Database(uri).browse(table).rows != edited.rows)
        throw std::runtime_error("A stale deletion left a partially applied batch.");
    Database::apply(uri, "", {{table, ChangeKind::remove, edited.snapshots[0], {}, std::nullopt, captured(edited, 0)},
                              {table, ChangeKind::remove, edited.snapshots[1], {}, std::nullopt, captured(edited, 1)}});
    const RelationBookmark fixture{"public", "dbcowboy_stage_identity_check"};
    const auto create = "CREATE TABLE public.dbcowboy_stage_identity_check (id integer PRIMARY KEY)";
    const auto drop = "DROP TABLE public.dbcowboy_stage_identity_check";
    Database::writeBatch(uri, "", {create});
    const auto original = Database::catalogueRelation(Database(uri).visibleRelation(fixture).rows.at(0));
    Database::writeBatch(uri, "", {drop, create, "INSERT INTO public.dbcowboy_stage_identity_check VALUES (1)"});
    const auto replacement = Database::catalogueRelation(Database(uri).visibleRelation(fixture).rows.at(0));
    bool refused = false;
    try { Database::apply(uri, "", {{original, ChangeKind::insert, {}, R"({"id":2})"}}); }
    catch (const std::runtime_error& error) {
        if (std::string(error.what()).find("was replaced") == std::string::npos) throw;
        refused = true;
    }
    const auto rows = Database(uri).browse(replacement).rows;
    Database::writeBatch(uri, "", {drop});
    if (original.objectId.empty() || replacement.objectId.empty() || replacement.objectId == original.objectId ||
        !refused || rows != std::vector<std::vector<std::string>>{{"1"}})
        throw std::runtime_error("A stale batch wrote to a replacement relation with the same name.");
}

void checkWrites(const std::string& uri) {
    const auto facts = Database(uri).query(Database::overview, 1);
    if (facts.rows.empty() || facts.rows.front().size() != 6 || facts.rows.front()[3] == "0" ||
        facts.rows.front()[5] == "0" || facts.rows.front()[1].empty())
        throw std::runtime_error("PostgreSQL overview did not describe the fixture database.");
    Relation relation{"public", "shipments"};
    const auto initial = Database(uri).browse(relation);
    auto snapshot = [](const Result& result, const std::string& id) {
        for (size_t i = 0; i < result.rows.size(); ++i)
            if (result.rows[i][0] == id) return result.snapshots.at(i);
        throw std::runtime_error("Missing fixture row " + id + ".");
    };
    RowChange update{relation, ChangeKind::update, snapshot(initial, "101"), R"({"destination":"Test update"})"};
    Database::apply(uri, "", {{relation, ChangeKind::insert, "", R"({"id":999,"destination":"Test"})"}, update});
    try {
        Database::apply(uri, "", {{relation, ChangeKind::insert, "", R"({"id":998,"destination":"Rollback"})"}, update});
        throw std::runtime_error("A stale edit was accepted.");
    } catch (const std::runtime_error& error) {
        if (std::string(error.what()).find("batch was rolled back") == std::string::npos) throw;
    }
    auto updated = Database(uri).browse(relation);
    if (updated.rows.size() != 4 || updated.csv().find("\"999\",\"Test\",\"DEN\"") == std::string::npos ||
            updated.csv().find("\"101\",\"Test update\",\"DEN\"") == std::string::npos ||
            updated.csv().find("\"998\"") != std::string::npos)
        throw std::runtime_error("Staged inserts, updates or rollback did not match the fixture.");
    Database::apply(uri, "", {{relation, ChangeKind::remove, snapshot(updated, "999"), ""},
        {relation, ChangeKind::update, snapshot(updated, "101"), R"({"destination":"Durango"})"}});
}
