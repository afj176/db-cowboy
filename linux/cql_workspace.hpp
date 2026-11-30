#pragma once

#include "engine_uri.hpp"
#include "server_overview.hpp"
#include "cql_model.hpp"
#include "cql_trace.hpp"
#include "cql_search.hpp"
#include "system_ca.hpp"

#include "database.hpp"

#include <cassandra.h>
#include <fstream>

class CqlWorkspace {
    template<class T, void (*Release)(T*)>
    using Handle = std::unique_ptr<T, decltype(Release)>;

    std::string host, keyspace, user, password;
    int port = 9042;
    bool tls = false;

    struct DriverFailure : std::runtime_error {
        CassError code;
        explicit DriverFailure(CassError value, const std::string& detail = {})
            : std::runtime_error(detail.empty() ? cass_error_desc(value) : detail), code(value) {}
    };
    static void verify(CassError error) {
        if (error != CASS_OK) throw DriverFailure(error);
    }

    static std::string boundedText(const char* chars, size_t length) {
        if (!chars) return {};
        const auto shortened = length > 2400;
        const auto limit = std::min(length, size_t(2400));
        std::string text;
        for (size_t i = 0; i < limit; ++i) {
            if (chars[i] == '\0') text += "\\0";
            else text += chars[i];
        }
        std::unique_ptr<char, decltype(&g_free)> utf8(g_utf8_make_valid(text.data(), text.size()), g_free);
        return std::string(utf8.get()) + (shortened ? "…" : "");
    }

    static void wait(CassFuture* future, GCancellable* cancel, bool statement = false) {
        do {
            if (cancel && g_cancellable_is_cancelled(cancel)) throw std::runtime_error("CQL request cancelled.");
        } while (!cass_future_wait_timed(future, 50000));
        if (cancel && g_cancellable_is_cancelled(cancel)) throw std::runtime_error("CQL request cancelled.");
        const auto code = cass_future_error_code(future);
        if (statement && (code == CASS_ERROR_SERVER_INVALID_QUERY || code == CASS_ERROR_SERVER_SYNTAX_ERROR)) {
            const char* message{};
            size_t length{};
            cass_future_error_message(future, &message, &length);
            throw DriverFailure(code, boundedText(message, length));
        }
        verify(code);
    }

    static std::string identifier(const std::string& input) {
        std::string quoted = "\"";
        for (char c : input) { quoted += c; if (c == '"') quoted += c; }
        return quoted + '"';
    }

    static void configureTls(CassCluster* cluster) {
        Handle<CassSsl, cass_ssl_free> ssl(cass_ssl_new(), cass_ssl_free);
        const auto bundle = systemCABundle();
        std::ifstream source(bundle ? bundle : "");
        if (!bundle || !source) throw std::runtime_error("The system CA bundle is unavailable.");
        std::string line, certificate;
        int trusted = 0;
        while (std::getline(source, line)) {
            if (line == "-----BEGIN CERTIFICATE-----") certificate.clear();
            certificate += line + '\n';
            if (line == "-----END CERTIFICATE-----") {
                verify(cass_ssl_add_trusted_cert_n(ssl.get(), certificate.data(), certificate.size()));
                ++trusted;
            }
        }
        if (!trusted) throw std::runtime_error("The system CA bundle is empty.");
        cass_ssl_set_verify_flags(ssl.get(), CASS_SSL_VERIFY_PEER_CERT | CASS_SSL_VERIFY_PEER_IDENTITY);
        cass_cluster_set_ssl(cluster, ssl.get());
    }

    auto connect(GCancellable* cancel) const {
        Handle<CassCluster, cass_cluster_free> cluster(cass_cluster_new(), cass_cluster_free);
        verify(cass_cluster_set_contact_points(cluster.get(), host.c_str()));
        verify(cass_cluster_set_port(cluster.get(), port));
        verify(cass_cluster_set_protocol_version(cluster.get(), 4));
        if (g_hostname_is_ip_address(host.c_str())) cass_cluster_set_whitelist_filtering(cluster.get(), host.c_str());
        cass_cluster_set_connect_timeout(cluster.get(), 5000);
        cass_cluster_set_request_timeout(cluster.get(), 10000);
        if (!user.empty()) cass_cluster_set_credentials(cluster.get(), user.c_str(), password.c_str());
        if (tls) configureTls(cluster.get());
        Handle<CassSession, cass_session_free> session(cass_session_new(), cass_session_free);
        Handle<CassFuture, cass_future_free> future(cass_session_connect(session.get(), cluster.get()), cass_future_free);
        wait(future.get(), cancel);
        return session;
    }

    static std::string display(const CassValue* value, unsigned depth = 0) {
        if (!value || cass_value_is_null(value)) return "NULL";
        if (depth >= 4) return "…";
        const auto type = cass_value_type(value);
        const char* chars{};
        size_t length{};
        if (type == CASS_VALUE_TYPE_ASCII || type == CASS_VALUE_TYPE_TEXT || type == CASS_VALUE_TYPE_VARCHAR) {
            verify(cass_value_get_string(value, &chars, &length));
            return boundedText(chars, length);
        }
        cass_int8_t tiny{};
        cass_int16_t small{};
        cass_int32_t integer{};
        cass_uint32_t date{};
        cass_int64_t large{};
        cass_float_t single{};
        cass_double_t number{};
        cass_bool_t boolean{};
        CassUuid uuid{};
        CassInet inet{};
        if (cass_value_get_int8(value, &tiny) == CASS_OK) return std::to_string(tiny);
        if (cass_value_get_int16(value, &small) == CASS_OK) return std::to_string(small);
        if (cass_value_get_int32(value, &integer) == CASS_OK) return std::to_string(integer);
        if (cass_value_get_uint32(value, &date) == CASS_OK) return std::to_string(cass_date_time_to_epoch(date, 0));
        if (cass_value_get_int64(value, &large) == CASS_OK) return std::to_string(large);
        if (cass_value_get_float(value, &single) == CASS_OK) return std::to_string(single);
        if (cass_value_get_double(value, &number) == CASS_OK) return std::to_string(number);
        if (cass_value_get_bool(value, &boolean) == CASS_OK) return boolean ? "true" : "false";
        if (cass_value_get_uuid(value, &uuid) == CASS_OK) {
            char buffer[CASS_UUID_STRING_LENGTH]; cass_uuid_string(uuid, buffer); return buffer;
        }
        if (cass_value_get_inet(value, &inet) == CASS_OK) {
            char buffer[CASS_INET_STRING_LENGTH]; cass_inet_string(inet, buffer); return buffer;
        }
        if (type == CASS_VALUE_TYPE_LIST || type == CASS_VALUE_TYPE_SET || type == CASS_VALUE_TYPE_MAP ||
            type == CASS_VALUE_TYPE_TUPLE || type == CASS_VALUE_TYPE_UDT) {
            const bool map = type == CASS_VALUE_TYPE_MAP, udt = type == CASS_VALUE_TYPE_UDT;
            Handle<CassIterator, cass_iterator_free> items(map ? cass_iterator_from_map(value) :
                udt ? cass_iterator_fields_from_user_type(value) :
                type == CASS_VALUE_TYPE_TUPLE ? cass_iterator_from_tuple(value) : cass_iterator_from_collection(value), cass_iterator_free);
            std::string result = map || udt ? "{" : "[";
            for (int index = 0; items && cass_iterator_next(items.get()); ++index) {
                if (index) result += ", ";
                if (index == 12) { result += "…"; break; }
                if (map) result += display(cass_iterator_get_map_key(items.get()), depth + 1) + ": " +
                    display(cass_iterator_get_map_value(items.get()), depth + 1);
                else if (udt) {
                    verify(cass_iterator_get_user_type_field_name(items.get(), &chars, &length));
                    result += std::string(chars, length) + ": " + display(cass_iterator_get_user_type_field_value(items.get()), depth + 1);
                } else result += display(cass_iterator_get_value(items.get()), depth + 1);
            }
            return result + (map || udt ? "}" : "]");
        }
        const cass_byte_t* bytes{};
        if (cass_value_get_bytes(value, &bytes, &length) == CASS_OK) {
            static constexpr char hex[] = "0123456789ABCDEF";
            std::string result = "0x";
            for (size_t i = 0; i < std::min(length, size_t(32)); ++i) {
                result += hex[bytes[i] >> 4];
                result += hex[bytes[i] & 15];
            }
            return result + (length > 32 ? "… · " : " · ") + std::to_string(length) + " bytes";
        }
        return "CQL type " + std::to_string(type);
    }

public:
    struct Page { Result rows; std::string next; };
    std::string engine;
    const std::string& keyspaceName() const { return keyspace; }
        std::string identity() const {
        return (host.find(':') != std::string::npos ? "[" + host + "]" : host) + ":" + std::to_string(port) + "/" + keyspace;
    }

    explicit CqlWorkspace(const std::string& address) {
        std::unique_ptr<GUri, decltype(&g_uri_unref)> uri(g_uri_parse(address.c_str(), G_URI_FLAGS_HAS_PASSWORD, nullptr), g_uri_unref);
        if (!uri) throw std::runtime_error("Enter a cassandra:// or scylla:// connection URI.");
        auto value = [](const char* part) { return std::string(part ? part : ""); };
        const auto scheme = value(g_uri_get_scheme(uri.get()));
        const auto path = value(g_uri_get_path(uri.get()));
        const auto option = value(g_uri_get_query(uri.get()));
        const auto specifiedPort = g_uri_get_port(uri.get());
        host = value(g_uri_get_host(uri.get()));
        user = value(g_uri_get_user(uri.get()));
        password = value(g_uri_get_password(uri.get()));
        if ((scheme != "cassandra" && scheme != "scylla") || host.empty() || host.find(',') != std::string::npos ||
            !path.starts_with("/") || path.size() < 2 || path.find('/', 1) != std::string::npos ||
            g_uri_get_fragment(uri.get()) || specifiedPort == 0 || specifiedPort > 65535 ||
            (!option.empty() && option != "tls=verify-full" && option != "tls=disable") ||
            (user.empty() && !password.empty()))
            throw std::runtime_error("Enter a CQL URI with a keyspace and valid connection settings.");
        keyspace = path.substr(1);
        port = specifiedPort < 0 ? 9042 : specifiedPort;
        std::unique_ptr<GInetAddress, decltype(&g_object_unref)> ip(g_inet_address_new_from_string(host.c_str()), g_object_unref);
        const bool local = host == "localhost" || (ip && g_inet_address_get_is_loopback(ip.get()));
        if (!local && option == "tls=disable") throw std::runtime_error("Remote CQL endpoints require verified TLS.");
        tls = !local || option == "tls=verify-full";
        engine = scheme == "scylla" ? "ScyllaDB" : "Cassandra";
    }

    // Saved connections (README, Saved connections): split with this class's own URI parser.
    static SplitAddress splitPassword(const std::string& address) {
        const CqlWorkspace parsed(address);
        return EngineUri::split(address);
    }
    static std::string withPassword(const std::string& address, const std::string& password) {
        return EngineUri::withPassword(address, password);
    }
    static bool signsIn(const std::string& address) { return EngineUri::signsIn(address); }

    static void validate(std::string_view query) {
        const auto invalid = [] { throw std::runtime_error("Run one read-only CQL SELECT statement."); };
        if (query.empty() || query.size() > 128 * 1024 || query.find('\0') != query.npos) invalid();
        bool started = false, ended = false;
        for (size_t i = 0; i < query.size();) {
            const auto rest = query.substr(i);
            const char c = query[i];
            if (g_ascii_isspace(c) || c == '\f') { ++i; continue; }
            if (rest.starts_with("--") || rest.starts_with("//")) {
                const auto end = query.find_first_of("\r\n", i + 2);
                i = end == query.npos ? query.size() : end;
                continue;
            }
            if (rest.starts_with("/*") || (started && !ended && rest.starts_with("$$"))) {
                const auto end = query.find(rest.starts_with("/*") ? "*/" : "$$", i + 2);
                if (end == query.npos) invalid();
                i = end + 2;
                continue;
            }
            if (ended) invalid();
            if (!started) {
                if (rest.size() < 6 || g_ascii_strncasecmp(rest.data(), "SELECT", 6) != 0 ||
                    (rest.size() > 6 && (g_ascii_isalnum(rest[6]) || rest[6] == '_'))) invalid();
                started = true; i += 6; continue;
            }
            if (c == ';') ended = true;
            if (c == '\'' || c == '"') {
                while (true) {
                    const auto end = query.find(c, i + 1);
                    if (end == query.npos) invalid();
                    i = end + 1;
                    if (i == query.size() || query[i] != c) break;
                }
            } else ++i;
        }
        if (!started) invalid();
    }

private:
    static Page execute(CassSession* session, const std::string& source, std::initializer_list<std::string_view> bindings,
                        const std::string& token, GCancellable* cancel) {
        Handle<CassStatement, cass_statement_free> statement(cass_statement_new_n(source.data(), source.size(), bindings.size()), cass_statement_free);
        verify(cass_statement_set_consistency(statement.get(), CASS_CONSISTENCY_LOCAL_ONE));
        verify(cass_statement_set_paging_size(statement.get(), 100));
        if (!token.empty()) verify(cass_statement_set_paging_state_token(statement.get(), token.data(), token.size()));
        size_t index = 0;
        for (auto value : bindings) verify(cass_statement_bind_string_n(statement.get(), index++, value.data(), value.size()));
        Handle<CassFuture, cass_future_free> future(cass_session_execute(session, statement.get()), cass_future_free);
        wait(future.get(), cancel, true);
        Handle<const CassResult, cass_result_free> result(cass_future_get_result(future.get()), cass_result_free);
        if (!result) throw std::runtime_error("CQL returned no result.");
        Page output;
        for (size_t column = 0; column < cass_result_column_count(result.get()); ++column) {
            const char* name{};
            size_t size{};
            verify(cass_result_column_name(result.get(), column, &name, &size));
            output.rows.columns.emplace_back(name, size);
        }
        Handle<CassIterator, cass_iterator_free> rows(cass_iterator_from_result(result.get()), cass_iterator_free);
        while (cass_iterator_next(rows.get())) {
            auto& cells = output.rows.rows.emplace_back();
            auto& nulls = output.rows.nullColumns.emplace_back();
            for (size_t column = 0; column < output.rows.columns.size(); ++column) {
                const auto cell = cass_row_get_column(cass_iterator_get_row(rows.get()), column);
                nulls.push_back(cass_value_is_null(cell));
                cells.push_back(display(cell));
            }
        }
        if (cass_result_has_more_pages(result.get())) {
            const char* bytes{};
            size_t length{};
            verify(cass_result_paging_state_token(result.get(), &bytes, &length));
            output.next.assign(bytes, length);
        }
        return output;
    }

public:
    struct Catalogue { std::string cluster, version; Result tables; };

    Catalogue discover(GCancellable* cancel) const {
        const auto session = connect(cancel);
        const auto found = execute(session.get(), "SELECT keyspace_name FROM system_schema.keyspaces WHERE keyspace_name = ?",
            {keyspace}, {}, cancel);
        if (found.rows.rows.empty()) throw std::runtime_error("The requested keyspace is unavailable.");
        const auto server = execute(session.get(), "SELECT cluster_name, release_version FROM system.local", {}, {}, cancel);
        if (server.rows.rows.empty()) throw std::runtime_error("CQL returned no node metadata.");
        const auto cluster = server.rows.isNull(0, 0) ? std::string{} : server.rows.rows.front()[0];
        auto version = server.rows.rows.front()[1];
        if (engine == "ScyllaDB") {
            version = "Cassandra compatibility " + version;
            try {
                const auto local = execute(session.get(), "SELECT version FROM system.versions WHERE key = 'local'", {}, {}, cancel);
                if (!local.rows.rows.empty() && !local.rows.isNull(0, 0)) version = local.rows.rows.front()[0];
            } catch (const DriverFailure& error) {
                if (error.code != CASS_ERROR_SERVER_UNAUTHORIZED && error.code != CASS_ERROR_SERVER_INVALID_QUERY) throw;
            }
        }
        const std::string statement = "SELECT table_name, default_time_to_live, gc_grace_seconds FROM system_schema.tables WHERE keyspace_name = ?";
        auto page = execute(session.get(), statement, {keyspace}, {}, cancel);
        auto tables = std::move(page.rows);
        while (!page.next.empty()) {
            page = execute(session.get(), statement, {keyspace}, page.next, cancel);
            std::ranges::move(page.rows.rows, std::back_inserter(tables.rows));
        }
        std::ranges::sort(tables.rows);
        return {cluster, std::move(version), std::move(tables)};
    }
    // Cluster, version, data center and node count from the system tables, and the connected clients from
    // system_views.clients (Cassandra 4.0+) or system.clients (ScyllaDB).
    ServerOverview serverStatus(GCancellable* cancel) const {
        const auto session = connect(cancel);
        const auto local = execute(session.get(), "SELECT cluster_name, release_version, data_center, rack, partitioner, cql_version FROM system.local", {}, {}, cancel);
        const auto value = [&](size_t column) {
            return local.rows.rows.empty() || local.rows.isNull(0, column) || column >= local.rows.rows.front().size() ? std::string{} : local.rows.rows.front()[column];
        };
        size_t peers = 0;
        for (const auto* table : {"system.peers_v2", "system.peers"}) {
            try { peers = execute(session.get(), std::string("SELECT peer FROM ") + table, {}, {}, cancel).rows.rows.size(); break; }
            catch (const std::exception&) {}
        }
        auto partitioner = value(4);
        if (const auto dot = partitioner.rfind('.'); dot != std::string::npos) partitioner = partitioner.substr(dot + 1);
        std::string place = value(2);
        if (!value(3).empty()) place += (place.empty() ? "" : " · ") + value(3);
        ServerOverview overview;
        overview.facts = ServerFacts::kept({{"Engine", engine}, {"Cluster", value(0)}, {"Version", value(1)}, {"Data center", place},
            {"Nodes", std::to_string(peers + 1)}, {"Partitioner", partitioner}, {"CQL", value(5)}});
        overview.activity.columns = {"Address", "User", "Driver", "Requests", "Stage", "Keyspace"};
        overview.note = "This server has no clients table to read (it needs Cassandra 4.0 or later, or ScyllaDB).";
        for (const auto* table : {"system_views.clients", "system.clients"}) {
            try {
                const auto page = execute(session.get(), std::string("SELECT address, port, username, driver_name, driver_version, request_count, connection_stage, keyspace_name FROM ") + table, {}, {}, cancel);
                for (const auto& client : page.rows.rows) {
                    if (client.size() < 8 || overview.activity.rows.size() >= 200) break;
                    auto driver = client[3];
                    if (!client[4].empty()) driver += (driver.empty() ? "" : " ") + client[4];
                    overview.activity.rows.push_back({client[0] + ":" + client[1], client[2], driver, client[5], client[6], client[7]});
                    overview.activity.nullColumns.push_back(std::vector<bool>(6, false));
                }
                overview.note = "Clients connected to this node.";
                break;
            } catch (const DriverFailure& error) {
                if (error.code == CASS_ERROR_SERVER_UNAUTHORIZED) { overview.note = "This account may not read the clients table."; break; }
            } catch (const std::exception&) {}
        }
        return overview;
    }

    Page columns(const std::string& table, const std::string& token, GCancellable* cancel) const {
        const auto session = connect(cancel);
        return execute(session.get(), "SELECT column_name, kind, position, type, clustering_order FROM system_schema.columns WHERE keyspace_name = ? AND table_name = ?",
            {keyspace, table}, token, cancel);
    }
    Page indexes(const std::string& table, const std::string& token, GCancellable* cancel) const {
        const auto session = connect(cancel);
        return execute(session.get(), R"cql(SELECT index_name AS "Index", kind AS "Kind", options AS "Target and options"
            FROM system_schema.indexes WHERE keyspace_name = ? AND table_name = ?)cql", {keyspace, table}, token, cancel);
    }
    Page browse(const std::string& table, const std::string& token, GCancellable* cancel) const {
        const auto session = connect(cancel);
        return execute(session.get(), "SELECT * FROM " + identifier(keyspace) + "." + identifier(table), {}, token, cancel);
    }
    // The table's keys, columns and indexed columns from system_schema, for the data model card.
    // The keyspace's indexes and vector columns, with each table's key for labels (README, Cassandra search).
    CqlSearch::Reading searchTargets(GCancellable* cancel) const {
        const auto session = connect(cancel);
        CqlSearch::Reading reading;
        reading.keyspace = keyspace;
        struct Column { std::string table, column, kind; int position; std::string type; };
        std::vector<Column> columns;
        std::string token;
        do {
            const auto page = execute(session.get(), "SELECT table_name, column_name, kind, position, type FROM system_schema.columns WHERE keyspace_name = ?",
                {keyspace}, token, cancel);
            for (const auto& row : page.rows.rows) columns.push_back({row[0], row[1], row[2], std::atoi(row[3].c_str()), row[4]});
            token = page.next;
        } while (!token.empty());
        do {
            const auto page = execute(session.get(), "SELECT table_name, index_name, kind, options FROM system_schema.indexes WHERE keyspace_name = ?",
                {keyspace}, token, cancel);
            for (const auto& row : page.rows.rows) {
                const auto options = CqlSearch::options(row[3]);
                std::string rest;
                for (const auto& [key, value] : options)
                    if (key != "target" && key != "class_name") rest += (rest.empty() ? "" : ", ") + key + "=" + value;
                reading.indexes.push_back({row[0], row[1], row[2] == "NULL" ? "" : row[2],
                    options.contains("target") ? CqlModel::indexTarget(options.at("target")) : "", options.contains("class_name") ? options.at("class_name") : "", rest});
            }
            token = page.next;
        } while (!token.empty());
        std::ranges::sort(reading.indexes, [](const auto& a, const auto& b) { return a.table != b.table ? a.table < b.table : a.name < b.name; });
        std::map<std::string, std::vector<Column>> tables;
        for (const auto& column : columns) tables[column.table].push_back(column);
        for (auto& [table, entries] : tables) {
            std::vector<Column> partition, clustering;
            for (const auto& c : entries) { if (c.kind == "partition_key") partition.push_back(c); else if (c.kind == "clustering") clustering.push_back(c); }
            std::ranges::sort(partition, {}, &Column::position);
            std::ranges::sort(clustering, {}, &Column::position);
            auto& keys = reading.keys[table];
            for (const auto& c : partition) keys.push_back(c.column);
            for (const auto& c : clustering) keys.push_back(c.column);
            auto& others = reading.others[table];
            for (const auto& c : entries) if ((c.kind == "regular" || c.kind == "static") && CqlSearch::dimensions(c.type) == 0) others.push_back(c.column);
            std::ranges::sort(others);
            std::ranges::sort(entries, {}, &Column::column);
            for (const auto& c : entries) {
                const auto size = CqlSearch::dimensions(c.type);
                if (size == 0) continue;
                const auto index = std::ranges::find_if(reading.indexes, [&](const auto& i) { return i.table == table && i.target == c.column && CqlSearch::sai(i.className); });
                std::string similarity;
                if (index != reading.indexes.end()) {
                    similarity = "COSINE";
                    const auto at = index->options.find("similarity_function=");
                    if (at != std::string::npos) {
                        const auto start = at + std::string("similarity_function=").size();
                        similarity = index->options.substr(start, index->options.find(", ", start) == std::string::npos ? std::string::npos : index->options.find(", ", start) - start);
                    }
                    for (auto& ch : similarity) ch = static_cast<char>(g_ascii_toupper(ch));
                }
                reading.vectors.push_back({table, c.column, size, index == reading.indexes.end() ? "" : index->name, similarity});
            }
        }
        return reading;
    }

    // The rows nearest a vector by ORDER BY … ANN OF, scored by the similarity the column's SAI index uses (README,
    // Cassandra search). Read at LOCAL_ONE, as ANN requires.
    SearchHits::Search searchVector(const CqlSearch::Reading& reading, const CqlSearch::VectorColumn& target, const std::string& input, int limit, GCancellable* cancel) const {
        if (target.index.empty()) throw std::invalid_argument(target.table + "." + target.column + " has no storage-attached index; ANN OF needs one.");
        const auto values = SearchHits::parseVector(input);
        if (target.dimensions > 0 && static_cast<int>(values.size()) != target.dimensions)
            throw std::invalid_argument(target.column + " holds vectors of " + std::to_string(target.dimensions) + " numbers; this one has " + std::to_string(values.size()) + ".");
        const auto vector = CqlSearch::literal(values);
        const auto keys = reading.keys.contains(target.table) ? reading.keys.at(target.table) : std::vector<std::string>{};
        auto shown = reading.others.contains(target.table) ? reading.others.at(target.table) : std::vector<std::string>{};
        if (shown.size() > 4) shown.resize(4);
        std::string select = "SELECT " + CqlSearch::scoreFunction(target.similarity) + "(" + identifier(target.column) + ", " + vector + ") AS score";
        for (const auto& c : keys) select += ", " + identifier(c);
        for (const auto& c : shown) select += ", " + identifier(c);
        select += " FROM " + identifier(keyspace) + "." + identifier(target.table) + " ORDER BY " + identifier(target.column) + " ANN OF " + vector +
            " LIMIT " + std::to_string(std::clamp(limit, 1, 100));
        const auto session = connect(cancel);
        const auto started = g_get_monotonic_time();
        Page page;
        try { page = execute(session.get(), select, {}, {}, cancel); }
        catch (const DriverFailure& error) {
            if (error.code == CASS_ERROR_SERVER_INVALID_QUERY || error.code == CASS_ERROR_SERVER_SYNTAX_ERROR)
                throw std::invalid_argument(std::string("The server couldn't run that search: ") + error.what());
            throw;
        }
        const auto first = input.find_first_not_of(" \t\r\n"), last = input.find_last_not_of(" \t\r\n");
        auto measure = CqlSearch::scoreFunction(target.similarity);
        std::ranges::replace(measure, '_', ' ');
        SearchHits::Search search{"Vector", target.table + "." + target.column, first == std::string::npos ? "" : input.substr(first, last - first + 1), measure, false, {}, 0};
        for (size_t r = 0; r < page.rows.rows.size(); ++r) {
            const auto& row = page.rows.rows[r];
            SearchHits::Hit hit;
            hit.score = g_ascii_strtod(row[0].c_str(), nullptr);
            for (size_t i = 0; i < keys.size(); ++i) hit.key += (i ? " · " : "") + (page.rows.isNull(r, 1 + i) ? std::string() : row[1 + i]);
            hit.label = hit.key;
            for (size_t i = 0; i < shown.size(); ++i) {
                const auto column = 1 + keys.size() + i;
                hit.fields.emplace_back(shown[i], page.rows.isNull(r, column) ? "" : SearchHits::clip(row[column], 160));
            }
            search.hits.push_back(std::move(hit));
        }
        search.milliseconds = SearchHits::since(started);
        return search;
    }

    CqlModel::Model model(const std::string& table, GCancellable* cancel) const {
        const auto session = connect(cancel);
        CqlModel::Model result{table, {}, {}};
        std::string token;
        do {
            const auto page = execute(session.get(), "SELECT column_name, kind, position, type, clustering_order FROM system_schema.columns WHERE keyspace_name = ? AND table_name = ?",
                {keyspace, table}, token, cancel);
            for (const auto& row : page.rows.rows) {
                auto order = row[4];
                for (auto& ch : order) ch = static_cast<char>(g_ascii_tolower(ch));
                result.columns.push_back({row[0], row[1], std::atoi(row[2].c_str()), row[3], order});
            }
            token = page.next;
        } while (!token.empty());
        // Options print as {class_name: …, target: note}; the target names the indexed column.
        const auto indexes = execute(session.get(), "SELECT options FROM system_schema.indexes WHERE keyspace_name = ? AND table_name = ?", {keyspace, table}, {}, cancel);
        for (const auto& row : indexes.rows.rows) {
            const auto at = row[0].find("target: ");
            if (at == std::string::npos) continue;
            auto end = row[0].find(", ", at);
            if (end == std::string::npos) end = row[0].rfind('}');
            const auto name = CqlModel::indexTarget(row[0].substr(at + 8, end - at - 8));
            if (!result.isIndexed(name)) result.indexed.push_back(name);
        }
        std::ranges::sort(result.indexed);
        return result;
    }

    // Runs one read-only query with tracing on and reads back what the server recorded in system_traces (README,
    // Cassandra tracing), waiting briefly for the trace to be written.
    CqlTrace::Trace trace(const std::string& source, GCancellable* cancel) const {
        validate(source);
        const auto session = connect(cancel);
        execute(session.get(), "USE " + identifier(keyspace), {}, {}, cancel);
        Handle<CassStatement, cass_statement_free> statement(cass_statement_new_n(source.data(), source.size(), 0), cass_statement_free);
        verify(cass_statement_set_consistency(statement.get(), CASS_CONSISTENCY_LOCAL_ONE));
        verify(cass_statement_set_paging_size(statement.get(), 100));
        verify(cass_statement_set_tracing(statement.get(), cass_true));
        Handle<CassFuture, cass_future_free> future(cass_session_execute(session.get(), statement.get()), cass_future_free);
        wait(future.get(), cancel, true);
        CassUuid id;
        verify(cass_future_tracing_id(future.get(), &id));
        char text[CASS_UUID_STRING_LENGTH];
        cass_uuid_string(id, text);
        const std::string uuid = text;
        CqlTrace::Trace result;
        try {
            for (int attempt = 0; attempt < 30; ++attempt) {
                const auto sessions = execute(session.get(), "SELECT coordinator, duration, request, started_at FROM system_traces.sessions WHERE session_id = " + uuid, {}, {}, cancel);
                if (!sessions.rows.rows.empty() && !sessions.rows.nullColumns[0][1]) {
                    const auto& row = sessions.rows.rows[0];
                    result.coordinator = row[0];
                    result.durationMicros = std::atoll(row[1].c_str());
                    result.request = row[2];
                    result.started = row[3];
                    break;
                }
                g_usleep(150'000);
            }
            std::string token;
            do {
                const auto page = execute(session.get(), "SELECT source, thread, source_elapsed, activity FROM system_traces.events WHERE session_id = " + uuid, {}, token, cancel);
                for (const auto& row : page.rows.rows) result.events.push_back({row[0], row[1], std::atoll(row[2].c_str()), row[3]});
                token = page.next;
            } while (!token.empty());
        } catch (const DriverFailure& failure) {
            if (failure.code == CASS_ERROR_SERVER_UNAUTHORIZED)
                throw std::runtime_error("The query ran, but reading its trace needs SELECT on system_traces.sessions and system_traces.events for this account.");
            throw;
        }
        if (result.coordinator.empty() && result.events.empty()) throw std::runtime_error("The server did not record a trace for this query.");
        return result;
    }

    Page query(const std::string& source, const std::string& token, GCancellable* cancel) const {
        validate(source);
        const auto session = connect(cancel);
        execute(session.get(), "USE " + identifier(keyspace), {}, {}, cancel);
        return execute(session.get(), source, {}, token, cancel);
    }
};
