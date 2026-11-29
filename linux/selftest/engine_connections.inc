// Saved engine connections and SSH host-key parsing (docs/engine-connections.md). No server needed.
// Runs as part of `dbcowboy --check` and on its own as `dbcowboy --check-connections`.
// Included inside main.cpp's anonymous namespace.
void checkEngineConnections() {
    auto require = [](bool condition, const std::string& message) { if (!condition) throw std::runtime_error(message); };

    // Each engine splits the password with its own URI parser and restores it unchanged.
    struct Case { const char* engine; std::string address, stripped, password; };
    const std::vector<Case> cases{
        {"mongodb", "mongodb://reader:s%40cret%3Aword@db1.example:27017,db2.example:27017/outfitters?replicaSet=rs0&tls=true",
            "mongodb://reader@db1.example:27017,db2.example:27017/outfitters?replicaSet=rs0&tls=true", "s@cret:word"},
        {"mongodb", "mongodb+srv://crew:pa55@cluster0.example.net/outfitters", "mongodb+srv://crew@cluster0.example.net/outfitters", "pa55"},
        {"mongodb", "mongodb://localhost:27017/outfitters", "mongodb://localhost:27017/outfitters", ""},
        {"redis", "rediss://reader:r%2Fd%40s@cache.example:6380/3", "rediss://reader@cache.example:6380/3", "r/d@s"},
        {"redis", "redis://:only-secret@127.0.0.1:6379/0", "redis://@127.0.0.1:6379/0", "only-secret"},
        {"redis", "redis://localhost:6379/0", "redis://localhost:6379/0", ""},
        {"mysql", "mysql://reader:p%40ss@127.0.0.1:3306/warehouse?tls=disable", "mysql://reader@127.0.0.1:3306/warehouse?tls=disable", "p@ss"},
        {"mysql", "mariadb://reader:m4ria-secret@[::1]:3307/warehouse", "mariadb://reader@[::1]:3307/warehouse", "m4ria-secret"},
        {"arango", "https://root:ar%20ango@arango.example:8529/registry", "https://root@arango.example:8529/registry", "ar ango"},
        {"arango", "http://reader@localhost:8529/registry", "http://reader@localhost:8529/registry", ""},
        {"cql", "scylla://cowboy:c%3Aql@10.0.0.5:9042/fleet?tls=verify-full", "scylla://cowboy@10.0.0.5:9042/fleet?tls=verify-full", "c:ql"},
        {"cql", "cassandra://localhost/fleet", "cassandra://localhost/fleet", ""},
    };
    for (const auto& item : cases) {
        const std::string engine = item.engine;
        SplitAddress split;
        std::string restored;
        bool signsIn = false;
        if (engine == "mongodb") {
            split = MongoWorkspace::splitPassword(item.address);
            restored = MongoWorkspace::withPassword(split.address, split.password);
            signsIn = MongoWorkspace::signsIn(split.address);
        } else if (engine == "redis") {
            split = RedisWorkspace::splitPassword(item.address);
            restored = RedisWorkspace::withPassword(split.address, split.password);
            signsIn = RedisWorkspace::signsIn(split.address);
            if (!split.password.empty()) require(RedisWorkspace(restored).identity() == RedisWorkspace(item.address).identity(),
                "Redis lost its endpoint when the password was restored.");
        } else if (engine == "mysql") {
            split = MySqlWorkspace::splitPassword(item.address);
            restored = MySqlWorkspace::withPassword(split.address, split.password);
            signsIn = MySqlWorkspace::signsIn(split.address);
            require(MySqlWorkspace(split.address).identity() == MySqlWorkspace(item.address).identity(),
                "MySQL saved address does not name the same endpoint.");
        } else if (engine == "arango") {
            split = ArangoWorkspace::splitPassword(item.address);
            restored = ArangoWorkspace::withPassword(split.address, split.password);
            signsIn = ArangoWorkspace::signsIn(split.address);
            require(ArangoWorkspace(split.address).name() == ArangoWorkspace(item.address).name(),
                "ArangoDB saved address does not name the same endpoint.");
        } else {
            split = CqlWorkspace::splitPassword(item.address);
            restored = CqlWorkspace::withPassword(split.address, split.password);
            signsIn = CqlWorkspace::signsIn(split.address);
            require(CqlWorkspace(split.address).identity() == CqlWorkspace(item.address).identity(),
                "CQL saved address does not name the same endpoint.");
        }
        require(split.address == item.stripped && split.password == item.password,
            engine + " password split failed: " + split.address);
        require(split.address.find(item.password.empty() ? std::string("\x01") : item.password) == std::string::npos,
            engine + " kept the password in the saved address.");
        require(restored == (item.password.empty() ? item.stripped : item.address), engine + " did not restore the address: " + restored);
        require(signsIn == (item.address.find('@') != std::string::npos), engine + " misread whether the address signs in.");
    }
    const auto sqlite = SqliteWorkspace::splitPassword("/tmp/fixture.db");
    require(sqlite.address == "/tmp/fixture.db" && sqlite.password.empty() && !SqliteWorkspace::signsIn(sqlite.address),
        "SQLite saved connections must store the file path only.");
    for (const auto invalid : {"redis://reader@remote.example:6379/0x", "mysql://127.0.0.1/warehouse", "cassandra://u:p@h/a/b"}) {
        bool rejected = false;
        try {
            if (std::string_view(invalid).starts_with("redis")) RedisWorkspace::splitPassword(invalid);
            else if (std::string_view(invalid).starts_with("mysql")) MySqlWorkspace::splitPassword(invalid);
            else CqlWorkspace::splitPassword(invalid);
        } catch (const std::exception&) { rejected = true; }
        require(rejected, std::string("A malformed address was accepted for saving: ") + invalid);
    }

    // engine-connections.json round trip, with no password anywhere in the file.
    std::unique_ptr<char, decltype(&g_free)> directory(g_dir_make_tmp("dbcowboy-engine-connections-XXXXXX", nullptr), g_free);
    require(directory != nullptr, "Could not create a settings fixture directory.");
    const WorkspaceStore store(directory.get());
    require(store.engineConnections().empty(), "A missing engine-connections.json should mean no saved connections.");
    std::vector<EngineConnection> saved;
    for (size_t i = 0; i < cases.size(); ++i) {
        std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free);
        EngineConnection item;
        item.id = id.get();
        item.engine = cases[i].engine;
        item.name = "Fixture “" + std::to_string(i) + "” ★";
        item.address = cases[i].stripped;
        item.passwordPolicy = static_cast<ProfilePasswordPolicy>(i % 3);
        item.favorite = i % 2 == 0;
        item.production = i % 4 == 1;
        item.lastConnected = i == 0 ? 0 : (1764400000 + static_cast<gint64>(i)) * G_USEC_PER_SEC;
        saved.push_back(std::move(item));
    }
    store.saveEngineConnections(saved);
    const auto path = std::string(directory.get()) + "/" + WorkspaceStore::engineConnectionsFile;
    gchar* contents = nullptr;
    gsize size = 0;
    require(g_file_get_contents(path.c_str(), &contents, &size, nullptr), "engine-connections.json was not written.");
    const std::string file(contents, size);
    g_free(contents);
    GStatBuf info{};
    require(g_stat(path.c_str(), &info) == 0 && (info.st_mode & 0777) == 0600, "engine-connections.json must be owner-only.");
    for (const auto& item : cases)
        require(item.password.empty() || file.find(item.password) == std::string::npos, "A password reached engine-connections.json.");
    for (const auto key : {"\"id\"", "\"engine\"", "\"name\"", "\"address\"", "\"passwordPolicy\"", "\"favorite\"", "\"production\"",
                           "\"lastConnected\"", "\"system\"", "\"session\"", "\"ask\""})
        require(file.find(key) != std::string::npos, std::string("engine-connections.json is missing ") + key);
    require(store.engineConnections() == saved, "engine-connections.json did not round-trip.");
    require(WorkspaceStore::parseEngineConnections(WorkspaceStore::engineConnectionsJson(saved)) == saved,
        "Engine connection JSON did not round-trip in memory.");
    for (const auto broken : {R"({"connections":[{"id":"nope","engine":"redis","name":"x","address":"redis://h","passwordPolicy":"ask"}]})",
                              R"({"connections":[{"id":"2c5f1b0e-4a41-4c3e-9a1d-7d0c3f1f4b11","engine":"oracle","name":"x","address":"x","passwordPolicy":"ask"}]})",
                              R"({"connections":{}})"}) {
        bool rejected = false;
        try { WorkspaceStore::parseEngineConnections(broken); } catch (const std::exception&) { rejected = true; }
        require(rejected, std::string("Invalid saved connections were accepted: ") + broken);
    }
    EngineConnectionLibrary library;
    library.attach(store);
    const auto redis = library.forEngine("redis");
    require(redis.size() == 3 && redis[0].favorite && redis[1].favorite == false && redis[1].lastConnected >= redis[2].lastConnected,
        "Saved connections must list favorites first, then the most recent.");
    require(library.recent().size() == saved.size() - 1 && library.recent().front().lastConnected == saved.back().lastConnected,
        "Recent connections must skip never-connected entries and lead with the latest.");
    library.erase(saved.front().id);
    require(store.engineConnections().size() == saved.size() - 1 && !library.find(saved.front().id), "Removing a saved connection failed.");
    std::filesystem::remove_all(directory.get());

    // known_hosts and fingerprint parsing for SSH host-key confirmation.
    require(SshHostKeys::knownHostsName("bastion.example", 22) == "bastion.example" &&
        SshHostKeys::knownHostsName("bastion.example", 2222) == "[bastion.example]:2222" &&
        SshHostKeys::knownHostsName("10.0.0.7", 55494) == "[10.0.0.7]:55494", "known_hosts host names are wrong.");
    const auto keygenOutput =
        "# Host [bastion.example]:2222 found: line 4\n"
        "[bastion.example]:2222 ssh-rsa AAAAB3NzaC1yc2EAAAADAQABAAABAQC7\n"
        "# Host [bastion.example]:2222 found: line 5\n"
        "|1|F1E1KeoE/eEWhi10WpGv4OdiO6Y=|3988QV0VE8wmZL7suNrYQLITLCg= ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl\n"
        "@revoked [bastion.example]:2222 ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIRevokedKeyMaterial\n";
    const auto known = SshHostKeys::preferredKey(keygenOutput);
    require(known && known->type == "ssh-ed25519" && known->key == "AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl" &&
        known->recorded() == "dbcowboy ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl",
        "known_hosts parsing did not pick the ED25519 key.");
    const auto scanned = SshHostKeys::preferredKey(
        "[127.0.0.1]:55494 ecdsa-sha2-nistp256 AAAAE2VjZHNhLXNoYTItbmlzdHAyNTY=\r\n"
        "[127.0.0.1]:55494 ssh-rsa AAAAB3NzaC1yc2E=\r\n"
        "[127.0.0.1]:55494 ssh-ed25519-cert-v01@openssh.com AAAAIHNzaC1lZDI1NTE5LWNlcnQ=\r\n");
    require(scanned && scanned->type == "ecdsa-sha2-nistp256", "ssh-keyscan parsing did not prefer ECDSA over RSA or accept CRLF.");
    require(!SshHostKeys::preferredKey("# only a comment\n\nbad line\nhost ssh-ed25519 not*base64\n"),
        "Malformed known_hosts lines were accepted.");
    const auto print = SshHostKeys::parseFingerprint("256 SHA256:uNiVztksCsDhcc0u9e8BujQXVUpKZIDTMczCvj3tD2s no comment (ED25519)\n");
    require(print && print->type == "ED25519" && print->hash == "SHA256:uNiVztksCsDhcc0u9e8BujQXVUpKZIDTMczCvj3tD2s" &&
        print->display() == "ED25519 SHA256:uNiVztksCsDhcc0u9e8BujQXVUpKZIDTMczCvj3tD2s", "ssh-keygen -l output was misread.");
    require(!SshHostKeys::parseFingerprint("256 MD5:aa:bb (ED25519)") && !SshHostKeys::parseFingerprint("(stdin) is not a public key file."),
        "A malformed fingerprint was accepted.");
    // Against the real ssh-keygen: a generated key's fingerprint, and lookup in a known_hosts file in the [host]:port form.
    std::unique_ptr<char, decltype(&g_free)> keys(g_dir_make_tmp("dbcowboy-host-keys-XXXXXX", nullptr), g_free);
    require(keys != nullptr, "Could not create a host-key fixture directory.");
    const std::string keyFile = std::string(keys.get()) + "/host";
    const auto generated = SshHostKeys::run({"/usr/bin/ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", keyFile});
    require(generated.exited && generated.status == 0, "ssh-keygen could not create a fixture key.");
    gchar* publicText = nullptr;
    require(g_file_get_contents((keyFile + ".pub").c_str(), &publicText, nullptr, nullptr), "The fixture public key is missing.");
    const std::string publicKey(publicText);
    g_free(publicText);
    const auto fixture = SshHostKeys::preferredKey("[bastion.test]:2222 " + publicKey);
    require(fixture.has_value(), "The fixture public key did not parse.");
    const auto expected = SshHostKeys::run({"/usr/bin/ssh-keygen", "-lf", keyFile + ".pub", "-E", "sha256"});
    const auto actual = SshHostKeys::fingerprint(*fixture);
    require(actual.type == "ED25519" && expected.out.find(actual.hash) != std::string::npos, "ssh-keygen fingerprints disagree.");
    const std::string knownFile = std::string(keys.get()) + "/known_hosts";
    const auto line = "[bastion.test]:2222 " + fixture->publicKey() + "\nother.test " + fixture->publicKey() + "\n";
    require(g_file_set_contents(knownFile.c_str(), line.c_str(), -1, nullptr), "Could not write the known_hosts fixture.");
    const auto listed = SshHostKeys::fromUserKnownHosts("bastion.test", 2222, knownFile);
    require(listed && *listed == *fixture, "A key listed as [host]:port in known_hosts was not found.");
    require(!SshHostKeys::fromUserKnownHosts("bastion.test", 22, knownFile) &&
        !SshHostKeys::fromUserKnownHosts("bastion.test", 2222, std::string(keys.get()) + "/missing"),
        "known_hosts lookup ignored the port or a missing file.");
    std::filesystem::remove_all(keys.get());
}

int runConnectionsCheck() {
    try {
        checkEngineConnections();
        std::cout << "Saved engine connections and SSH host-key parsing passed." << std::endl;
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << std::endl;
        return 1;
    }
}
