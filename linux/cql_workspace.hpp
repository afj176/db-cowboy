#pragma once

#include "engine_uri.hpp"
#include "server_overview.hpp"
#include "cql_model.hpp"
#include "cql_trace.hpp"
#include "cql_search.hpp"
#include "cql_cluster.hpp"
#include "cql_schema.hpp"
#include "cql_cells.hpp"
#include "cql_edits.hpp"
#include "system_ca.hpp"

#include "database.hpp"

#include <cassandra.h>
#include <fstream>
#include <functional>
#include <mutex>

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
        while (!cass_future_wait_timed(future, 50000)) {
            if (cancel && g_cancellable_is_cancelled(cancel)) {
                // Freeing a session while its connect or request is still in flight can block for good inside the
                // driver, so a cancelled read lets the call finish first; the connect and request timeouts bound it.
                cass_future_wait(future);
                break;
            }
        }
        if (cancel && g_cancellable_is_cancelled(cancel)) throw std::runtime_error("CQL request cancelled.");
        const auto code = cass_future_error_code(future);
        if (statement && (code == CASS_ERROR_SERVER_INVALID_QUERY || code == CASS_ERROR_SERVER_SYNTAX_ERROR || code == CASS_ERROR_SERVER_UNAVAILABLE)) {
            const char* message{};
            size_t length{};
            cass_future_error_message(future, &message, &length);
            throw DriverFailure(code, boundedText(message, length) +
                (code == CASS_ERROR_SERVER_UNAVAILABLE ? ": not enough replicas are up. Choose a lower read consistency." : ""));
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
                        const std::string& token, GCancellable* cancel, CassConsistency level = CASS_CONSISTENCY_LOCAL_ONE) {
        Handle<CassStatement, cass_statement_free> statement(cass_statement_new_n(source.data(), source.size(), bindings.size()), cass_statement_free);
        verify(cass_statement_set_consistency(statement.get(), level));
        if (level != CASS_CONSISTENCY_LOCAL_ONE) {
            // Report the server's own "cannot achieve consistency" rather than retrying on another host and ending with
            // "no hosts available".
            Handle<CassRetryPolicy, cass_retry_policy_free> fallthrough(cass_retry_policy_fallthrough_new(), cass_retry_policy_free);
            verify(cass_statement_set_retry_policy(statement.get(), fallthrough.get()));
        }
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

    // ---- Cluster, hot spots, node health, options, schema objects and write times ----

    // A value as the workspace shows it, or empty when the column is missing or null.
    static std::string cell(const CassRow* row, const char* column) {
        const auto value = cass_row_get_column_by_name(row, column);
        return !value || cass_value_is_null(value) ? std::string() : display(value);
    }

    // Every row of a statement, page by page, handed to read with the raw driver row (for counts and tuples).
    static void eachRow(CassSession* session, const std::string& source, std::initializer_list<std::string_view> bindings, GCancellable* cancel,
                        const std::function<void(const CassRow*)>& read, size_t limit = 100000) {
        std::string token;
        size_t seen = 0;
        do {
            Handle<CassStatement, cass_statement_free> statement(cass_statement_new_n(source.data(), source.size(), bindings.size()), cass_statement_free);
            verify(cass_statement_set_consistency(statement.get(), CASS_CONSISTENCY_LOCAL_ONE));
            verify(cass_statement_set_paging_size(statement.get(), 1000));
            if (!token.empty()) verify(cass_statement_set_paging_state_token(statement.get(), token.data(), token.size()));
            size_t index = 0;
            for (auto value : bindings) verify(cass_statement_bind_string_n(statement.get(), index++, value.data(), value.size()));
            Handle<CassFuture, cass_future_free> future(cass_session_execute(session, statement.get()), cass_future_free);
            wait(future.get(), cancel, true);
            Handle<const CassResult, cass_result_free> result(cass_future_get_result(future.get()), cass_result_free);
            if (!result) throw std::runtime_error("CQL returned no result.");
            Handle<CassIterator, cass_iterator_free> rows(cass_iterator_from_result(result.get()), cass_iterator_free);
            while (cass_iterator_next(rows.get()) && seen++ < limit) read(cass_iterator_get_row(rows.get()));
            token.clear();
            if (seen < limit && cass_result_has_more_pages(result.get())) {
                const char* bytes{};
                size_t length{};
                verify(cass_result_paging_state_token(result.get(), &bytes, &length));
                token.assign(bytes, length);
            }
        } while (!token.empty());
    }

    // All rows of a small system table, following the paging state.
    static Result all(CassSession* session, const std::string& source, std::initializer_list<std::string_view> bindings, GCancellable* cancel) {
        auto page = execute(session, source, bindings, {}, cancel);
        auto rows = std::move(page.rows);
        while (!page.next.empty() && rows.rows.size() < 100000) {
            page = execute(session, source, bindings, page.next, cancel);
            std::ranges::move(page.rows.rows, std::back_inserter(rows.rows));
            std::ranges::move(page.rows.nullColumns, std::back_inserter(rows.nullColumns));
        }
        return rows;
    }

public:
    static CassConsistency consistency(const std::string& level) {
        if (level == "ONE") return CASS_CONSISTENCY_ONE;
        if (level == "TWO") return CASS_CONSISTENCY_TWO;
        if (level == "THREE") return CASS_CONSISTENCY_THREE;
        if (level == "QUORUM") return CASS_CONSISTENCY_QUORUM;
        if (level == "LOCAL_QUORUM") return CASS_CONSISTENCY_LOCAL_QUORUM;
        if (level == "ALL") return CASS_CONSISTENCY_ALL;
        return CASS_CONSISTENCY_LOCAL_ONE;
    }

    // Every node with its data center, rack, release, tokens, host ID and schema version, and on ScyllaDB the tablets of
    // each table from system.tablets (README, Cassandra cluster).
    CqlCluster::Reading topology(GCancellable* cancel) const {
        const auto session = connect(cancel);
        CqlCluster::Reading reading{engine, keyspace, {}, {}, {}};
        const auto node = [](const CassRow* row, std::string address, bool local) {
            const auto tokens = cass_row_get_column_by_name(row, "tokens");
            return CqlCluster::Node{std::move(address), cell(row, "data_center"), cell(row, "rack"), cell(row, "release_version"),
                tokens && !cass_value_is_null(tokens) ? static_cast<int>(cass_value_item_count(tokens)) : 0, cell(row, "host_id"), cell(row, "schema_version"), local};
        };
        eachRow(session.get(), "SELECT broadcast_address, listen_address, data_center, rack, release_version, tokens, host_id, schema_version FROM system.local WHERE key = 'local'",
            {}, cancel, [&](const CassRow* row) {
                auto address = cell(row, "broadcast_address");
                if (address.empty()) address = cell(row, "listen_address");
                reading.nodes.push_back(node(row, address.empty() ? host : address, true));
            });
        for (const auto* table : {"system.peers_v2", "system.peers"}) {
            try {
                std::vector<CqlCluster::Node> peers;
                eachRow(session.get(), std::string("SELECT peer, data_center, rack, release_version, tokens, host_id, schema_version FROM ") + table, {}, cancel,
                    [&](const CassRow* row) { peers.push_back(node(row, cell(row, "peer"), false)); }, 1000);
                std::ranges::move(peers, std::back_inserter(reading.nodes));
                break;
            } catch (const DriverFailure& error) {
                if (error.code != CASS_ERROR_SERVER_INVALID_QUERY) throw;
            }
        }
        if (engine != "ScyllaDB") { reading.tabletNote = CqlCluster::cassandraTablets; return reading; }
        try {
            std::map<std::pair<std::string, std::string>, CqlCluster::TabletTable> tablets;
            eachRow(session.get(), "SELECT keyspace_name, table_name, replicas FROM system.tablets", {}, cancel, [&](const CassRow* row) {
                const std::pair key{cell(row, "keyspace_name"), cell(row, "table_name")};
                auto& entry = tablets[key];
                entry.keyspace = key.first;
                entry.table = key.second;
                ++entry.tablets;
                const auto replicas = cass_row_get_column_by_name(row, "replicas");
                if (!replicas || cass_value_is_null(replicas)) return;
                Handle<CassIterator, cass_iterator_free> items(cass_iterator_from_collection(replicas), cass_iterator_free);
                while (items && cass_iterator_next(items.get())) {
                    Handle<CassIterator, cass_iterator_free> pair(cass_iterator_from_tuple(cass_iterator_get_value(items.get())), cass_iterator_free);
                    if (pair && cass_iterator_next(pair.get())) ++entry.replicas[display(cass_iterator_get_value(pair.get()))];
                }
            }, 200000);
            for (auto& [key, table] : tablets) reading.tablets.push_back(std::move(table));
            if (reading.tablets.empty()) reading.tabletNote = CqlCluster::noTablets;
        } catch (const DriverFailure& error) {
            if (error.code == CASS_ERROR_SERVER_UNAUTHORIZED) reading.tabletNote = CqlCluster::denied("system.tablets");
            else if (error.code == CASS_ERROR_SERVER_INVALID_QUERY) reading.tabletNote = "This ScyllaDB has no system.tablets; tablets need ScyllaDB 6.0 or later.";
            else throw;
        }
        return reading;
    }

    // ScyllaDB's records of large partitions, rows and cells in this keyspace (README, Cassandra hot spots).
    CqlCluster::Spots hotSpots(GCancellable* cancel) const {
        CqlCluster::Spots spots{engine, keyspace, {}, 0, {}};
        if (engine != "ScyllaDB") return spots;
        const auto session = connect(cancel);
        std::vector<std::string> denied;
        static const std::array<std::tuple<const char*, const char*, const char*>, 3> sources{{
            {"large_partitions", "partition", "partition_size"}, {"large_rows", "row", "row_size"}, {"large_cells", "cell", "cell_size"}}};
        for (const auto& [table, kind, size] : sources) {
            try {
                eachRow(session.get(), std::string("SELECT * FROM system.") + table, {}, cancel, [&](const CassRow* row) {
                    if (cell(row, "keyspace_name") != keyspace) { ++spots.elsewhere; return; }
                    spots.items.push_back({kind, cell(row, "table_name"), static_cast<long long>(ServerFacts::number(cell(row, size)).value_or(0)),
                        cell(row, "partition_key"), cell(row, "clustering_key"), cell(row, "column_name"),
                        static_cast<long long>(ServerFacts::number(cell(row, "rows")).value_or(0)), cell(row, "compaction_time")});
                }, 5000);
            } catch (const DriverFailure& error) {
                if (error.code == CASS_ERROR_SERVER_UNAUTHORIZED) denied.push_back(std::string("system.") + table);
                else if (error.code == CASS_ERROR_SERVER_INVALID_QUERY) spots.note = std::string("This ScyllaDB has no system.") + table + ".";
                else throw;
            }
        }
        if (!denied.empty()) spots.note = CqlCluster::denied(CqlCluster::joined(denied));
        return spots;
    }

    // Thread pools, caches, running compactions and clients from Cassandra 4.0+ virtual tables, or ScyllaDB's
    // system.clients and system.runtime_info (README, Cassandra node health).
    CqlCluster::Health health(GCancellable* cancel) const {
        const auto session = connect(cancel);
        CqlCluster::Health health;
        health.engine = engine;
        const auto read = [&](const std::string& key, const std::string& source, const std::string& columns) -> std::optional<Result> {
            try { return all(session.get(), "SELECT " + columns + " FROM " + source, {}, cancel); }
            catch (const DriverFailure& error) {
                if (error.code == CASS_ERROR_SERVER_UNAUTHORIZED) health.notes[key] = CqlCluster::denied(source);
                else if (error.code == CASS_ERROR_SERVER_INVALID_QUERY) health.notes[key] = CqlCluster::missing(source, engine);
                else throw;
            }
            return std::nullopt;
        };
        if (engine == "ScyllaDB") {
            health.notes["pools"] = "ScyllaDB has no thread pool table: it runs one thread per core and schedules work itself.";
            health.notes["caches"] = "ScyllaDB has no caches table; its row cache counters are under Runtime.";
            health.notes["tasks"] = "ScyllaDB has no virtual table of running compactions; nodetool compactionstats lists them.";
            // ScyllaDB's system.clients has no request counts.
            health.clients = read("clients", "system.clients", "username, driver_name, driver_version, shard_id");
            health.runtime = read("runtime", "system.runtime_info", "group, item, value");
        } else {
            health.pools = read("pools", "system_views.thread_pools", "name, active_tasks, active_tasks_limit, blocked_tasks, blocked_tasks_all_time, completed_tasks, pending_tasks");
            health.caches = read("caches", "system_views.caches", "name, capacity_bytes, entry_count, hit_ratio, request_count, size_bytes");
            health.tasks = read("tasks", "system_views.sstable_tasks", "keyspace_name, table_name, kind, progress, total, unit");
            health.clients = read("clients", "system_views.clients", "username, driver_name, driver_version, request_count");
        }
        return health;
    }

    // "0.05" rather than the driver's "0.050000".
    static std::string trimmedNumber(std::string text) {
        if (!g_regex_match_simple(R"(\A-?\d+\.\d+\z)", text.c_str(), G_REGEX_DEFAULT, G_REGEX_MATCH_DEFAULT)) return text;
        while (text.ends_with("0")) text.pop_back();
        if (text.ends_with(".")) text.pop_back();
        return text;
    }

    // A table's options from system_schema.tables (and scylla_tables), with its keyspace's replication (README,
    // Cassandra schema).
    CqlSchema::Options options(const std::string& table, GCancellable* cancel) const {
        const auto session = connect(cancel);
        CqlSchema::Options options{engine, keyspace, table, {}, {}, {}, {}};
        const auto add = [&](const std::string& source, const std::string& label) {
            const auto page = execute(session.get(), "SELECT * FROM " + source + " WHERE keyspace_name = ? AND table_name = ?", {keyspace, table}, {}, cancel);
            if (page.rows.rows.empty()) return;
            for (size_t c = 0; c < page.rows.columns.size(); ++c) {
                const auto& name = page.rows.columns[c];
                if (name == "keyspace_name" || name == "table_name") continue;
                options.values.push_back({name, page.rows.isNull(0, c) ? "" : trimmedNumber(page.rows.rows[0][c]), label});
            }
        };
        add("system_schema.tables", "");
        if (options.values.empty()) throw std::invalid_argument(table + " is no longer in system_schema.tables.");
        const auto space = execute(session.get(), "SELECT replication, durable_writes FROM system_schema.keyspaces WHERE keyspace_name = ?", {keyspace}, {}, cancel);
        if (!space.rows.rows.empty()) {
            options.replication = space.rows.rows[0][0];
            options.durableWrites = space.rows.rows[0][1] == "true" ? "Yes" : "No";
        }
        if (engine == "ScyllaDB") {
            try {
                add("system_schema.scylla_tables", "ScyllaDB");
                const auto tablets = execute(session.get(), "SELECT initial_tablets FROM system_schema.scylla_keyspaces WHERE keyspace_name = ?", {keyspace}, {}, cancel);
                options.tablets = tablets.rows.rows.empty() || tablets.rows.isNull(0, 0) ? "Off: this keyspace uses vnodes" :
                    tablets.rows.rows[0][0] == "0" ? "On" : "On, starting with " + tablets.rows.rows[0][0];
            } catch (const DriverFailure& error) {
                if (error.code != CASS_ERROR_SERVER_INVALID_QUERY) throw;
            }
        }
        return options;
    }

    // The keyspace's types, materialized views, functions and aggregates, and its DESCRIBE output (README, Cassandra schema).
    CqlSchema::Objects objects(GCancellable* cancel) const {
        const auto session = connect(cancel);
        CqlSchema::Objects objects{engine, keyspace, {}, {}, {}, {}, {}, {}};
        const auto schema = [&](const std::string& source) { return all(session.get(), source, {keyspace}, cancel); };
        const auto text = [](const Result& rows, size_t r, size_t c) { return rows.isNull(r, c) ? std::string() : rows.rows[r][c]; };
        auto rows = schema("SELECT type_name, field_names, field_types FROM system_schema.types WHERE keyspace_name = ?");
        for (size_t r = 0; r < rows.rows.size(); ++r)
            objects.types.push_back({text(rows, r, 0), CqlSchema::pairs(CqlSchema::items(text(rows, r, 1)), CqlSchema::items(text(rows, r, 2)))});
        rows = schema("SELECT view_name, base_table_name, where_clause, include_all_columns FROM system_schema.views WHERE keyspace_name = ?");
        for (size_t r = 0; r < rows.rows.size(); ++r) objects.views.push_back({text(rows, r, 0), text(rows, r, 1), text(rows, r, 2), text(rows, r, 3) == "true"});
        rows = schema("SELECT function_name, argument_names, argument_types, return_type, language, called_on_null_input, body FROM system_schema.functions WHERE keyspace_name = ?");
        for (size_t r = 0; r < rows.rows.size(); ++r)
            objects.functions.push_back({text(rows, r, 0), CqlSchema::pairs(CqlSchema::items(text(rows, r, 1)), CqlSchema::items(text(rows, r, 2))),
                text(rows, r, 3), text(rows, r, 4), text(rows, r, 5) == "true", text(rows, r, 6)});
        rows = schema("SELECT aggregate_name, argument_types, state_func, state_type, final_func, initcond, return_type FROM system_schema.aggregates WHERE keyspace_name = ?");
        for (size_t r = 0; r < rows.rows.size(); ++r)
            objects.aggregates.push_back({text(rows, r, 0), CqlCluster::joined(CqlSchema::items(text(rows, r, 1))), text(rows, r, 2), text(rows, r, 3),
                text(rows, r, 4), text(rows, r, 5), text(rows, r, 6)});
        try {
            eachRow(session.get(), "DESCRIBE KEYSPACE " + identifier(keyspace), {}, cancel, [&](const CassRow* row) {
                objects.describe.push_back({cell(row, "type"), cell(row, "name"), cell(row, "create_statement")});
            }, 2000);
        } catch (const DriverFailure& error) {
            if (error.code == CASS_ERROR_SERVER_SYNTAX_ERROR || error.code == CASS_ERROR_SERVER_INVALID_QUERY) objects.describeNote = CqlSchema::noDescribe;
            else if (error.code == CASS_ERROR_SERVER_UNAUTHORIZED) objects.describeNote = "This account may not run DESCRIBE on this keyspace.";
            else throw;
        }
        return objects;
    }

    struct CellTimes { std::string key; std::vector<CqlCells::Cell> cells; };

    // Each cell's write time and remaining TTL for one row of a result, found again by its primary key (README,
    // Cassandra cells). value gives a column's shown text, or nullopt when the result lacks it.
    CellTimes cellTimes(const std::string& table, const std::function<std::optional<std::string>(const std::string&)>& value, const std::string& level,
                        GCancellable* cancel) const {
        const auto shape = model(table, cancel);
        if (shape.columns.empty()) throw std::invalid_argument(table + " is not a table in " + keyspace + ".");
        const auto plan = CqlCells::lookup(keyspace, shape, value);
        if (!plan.problem.empty()) throw std::invalid_argument(plan.problem);
        const auto session = connect(cancel);
        const auto page = execute(session.get(), plan.statement, {}, {}, cancel, consistency(level));
        if (page.rows.rows.empty()) throw std::runtime_error("No row has this key any more; it may have been deleted or expired since it was read.");
        CellTimes result{plan.key, {}};
        for (const auto& c : plan.others) if (c.kind == "Partition key" || c.kind == "Clustering") result.cells.push_back(c);
        for (size_t i = 0; i < plan.read.size(); ++i) {
            const auto& c = plan.read[i];
            const auto& row = page.rows.rows[0];
            CqlCells::Cell found{c.name, c.kind == "static" ? "Static" : "Regular", c.type, row[i * 3 + 2], std::nullopt, std::nullopt, ""};
            if (!page.rows.isNull(0, i * 3)) found.writeTime = std::stoll(row[i * 3]);
            if (!page.rows.isNull(0, i * 3 + 1)) found.ttl = std::stoi(row[i * 3 + 1]);
            result.cells.push_back(std::move(found));
        }
        for (const auto& c : plan.others) if (c.kind != "Partition key" && c.kind != "Clustering") result.cells.push_back(c);
        return result;
    }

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
        // ScyllaDB's system.clients has no request_count or keyspace_name.
        for (const auto& [table, full] : {std::pair{"system_views.clients", true}, std::pair{"system.clients", false}}) {
            try {
                const auto page = execute(session.get(), std::string("SELECT address, port, username, driver_name, driver_version, ") +
                    (full ? "request_count, connection_stage, keyspace_name" : "connection_stage") + " FROM " + table, {}, {}, cancel);
                for (const auto& client : page.rows.rows) {
                    if (client.size() < (full ? 8u : 6u) || overview.activity.rows.size() >= 200) break;
                    auto driver = client[3];
                    if (!client[4].empty()) driver += (driver.empty() ? "" : " ") + client[4];
                    overview.activity.rows.push_back({client[0] + ":" + client[1], client[2], driver,
                        full ? client[5] : "", full ? client[6] : client[5], full ? client[7] : ""});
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
    Page browse(const std::string& table, const std::string& token, GCancellable* cancel, const std::string& level = "LOCAL_ONE") const {
        const auto session = connect(cancel);
        // Row edits find a browsed row again by its primary key, so the key is read too, exactly, with toJson() after the
        // table's own columns (in SELECT *'s order) and kept in the result's snapshots instead of the grid.
        const auto shape = editShape(session.get(), table, cancel);
        if (!shape) return execute(session.get(), "SELECT * FROM " + identifier(keyspace) + "." + identifier(table), {}, token, cancel, consistency(level));
        const auto key = shape->primaryKey();
        std::string select;
        for (const auto& c : shape->columns) select += (select.empty() ? "" : ", ") + identifier(c.name);
        for (const auto& c : key) select += ", toJson(" + identifier(c.name) + ")";
        auto page = execute(session.get(), "SELECT " + select + " FROM " + identifier(keyspace) + "." + identifier(table), {}, token, cancel, consistency(level));
        const auto shown = shape->columns.size();
        page.rows.columns.resize(shown);
        for (size_t r = 0; r < page.rows.rows.size(); ++r) {
            auto& row = page.rows.rows[r];
            std::vector<EngineChanges::Cell> cells;
            try {
                for (size_t i = 0; i < key.size(); ++i) {
                    const auto json = page.rows.isNull(r, shown + i) ? std::nullopt : std::optional(row[shown + i]);
                    cells.push_back(CqlEdits::cell(CqlEdits::editForm(CqlEdits::fromJson(json, key[i].type, shape->types), key[i].type), key[i].type));
                }
                page.rows.snapshots.push_back(EngineChanges::Cell::encode(cells));
            } catch (const std::exception&) {
                page.rows.snapshots.push_back("");
            }
            row.resize(shown);
            if (r < page.rows.nullColumns.size()) page.rows.nullColumns[r].resize(shown);
        }
        return page;
    }

    // ---- Reviewed row edits (README, Cassandra and ScyllaDB row edits) ----
    // Browsing stays read-only; only apply writes, one change at a time, each as a lightweight transaction, stopping at
    // the first conflict or error. Values are exact CQL literals (cql_edits.hpp).

private:
    // Each table's columns, kinds and types as row edits last read them, for planning statements on the main thread.
    mutable std::mutex shapesLock;
    mutable std::map<std::string, CqlEdits::Shape> shapes;

    // A table's columns in SELECT *'s order with their kinds and types, and the keyspace's types; nullopt when it has none.
    std::optional<CqlEdits::Shape> editShape(CassSession* session, const std::string& table, GCancellable* cancel) const {
        std::vector<CqlEdits::Shape::Raw> raw;
        eachRow(session, "SELECT column_name, kind, position, type FROM system_schema.columns WHERE keyspace_name = ? AND table_name = ?",
            {keyspace, table}, cancel, [&](const CassRow* row) {
                const auto position = cass_row_get_column_by_name(row, "position");
                cass_int32_t value = -1;
                if (position && !cass_value_is_null(position)) cass_value_get_int32(position, &value);
                raw.push_back({cell(row, "column_name"), cell(row, "kind"), value, cell(row, "type")});
            });
        if (raw.empty()) return std::nullopt;
        CqlEdits::UserTypes types;
        eachRow(session, "SELECT type_name, field_names, field_types FROM system_schema.types WHERE keyspace_name = ?", {keyspace}, cancel,
            [&](const CassRow* row) {
                const auto list = [&](const char* column) {
                    std::vector<std::string> items;
                    const auto value = cass_row_get_column_by_name(row, column);
                    if (!value || cass_value_is_null(value)) return items;
                    Handle<CassIterator, cass_iterator_free> each(cass_iterator_from_collection(value), cass_iterator_free);
                    while (each && cass_iterator_next(each.get())) {
                        const char* chars{};
                        size_t length{};
                        if (cass_value_get_string(cass_iterator_get_value(each.get()), &chars, &length) == CASS_OK) items.emplace_back(chars, length);
                    }
                    return items;
                };
                const auto names = list("field_names"), fieldTypes = list("field_types");
                try {
                    std::vector<CqlEdits::Field> fields;
                    for (size_t i = 0; i < std::min(names.size(), fieldTypes.size()); ++i) fields.push_back({names[i], CqlEdits::parseType(fieldTypes[i])});
                    types[cell(row, "type_name")] = std::move(fields);
                } catch (const CqlEdits::Problem&) {}
            });
        try { return CqlEdits::Shape{table, CqlEdits::Shape::ordered(std::move(raw)), std::move(types)}; }
        catch (const CqlEdits::Problem&) { return std::nullopt; }
    }

    std::pair<EngineChanges::Table, std::optional<CqlEdits::Shape>> inspect(CassSession* session, const std::string& name, GCancellable* cancel) const {
        EngineChanges::Table table;
        table.name = name;
        const auto shape = editShape(session, name, cancel);
        if (!shape) {
            table.readOnly = name + " is no longer in " + keyspace + ", or its column types can't be read. Refresh the schema.";
            return {table, std::nullopt};
        }
        std::string keyNames;
        for (const auto& c : shape->columns) {
            EngineChanges::Column column;
            column.name = c.name;
            column.type = c.typeName;
            column.nullable = !c.key();
            column.key = c.key();
            table.columns.push_back(column);
            if (c.key()) {
                table.key.push_back(c.name);
                keyNames += (keyNames.empty() ? "" : ", ") + c.name;
            }
        }
        table.keyDescription = "the primary key (" + keyNames + ")";
        if (keyspace.starts_with("system")) table.readOnly = keyspace + " is a system keyspace, so its tables are read-only here.";
        else if (std::ranges::any_of(shape->columns, [](const auto& c) { return c.type.name == "counter"; }))
            table.readOnly = name + " is a counter table. Counters can't be edited this way: they only change by increments (UPDATE … SET c = c + 1), which can't be shown as before → after or checked for conflicts.";
        else
            for (const auto& c : shape->columns)
                if (const auto why = CqlEdits::unsupported(c.type, shape->types); !why.empty()) {
                    table.readOnly = name + "'s column " + c.name + " uses " + why + ", so the table is read-only here.";
                    break;
                }
        {
            std::lock_guard guard(shapesLock);
            shapes[name] = *shape;
        }
        return {table, shape};
    }

    CqlEdits::Shape knownShape(const std::string& table) const {
        std::lock_guard guard(shapesLock);
        const auto found = shapes.find(table);
        if (found == shapes.end()) throw std::runtime_error("Turn row edits on for " + table + " again to see its statements.");
        return found->second;
    }

public:
    EngineChanges::Table describe(const std::string& table, GCancellable* cancel) const {
        const auto session = connect(cancel);
        return inspect(session.get(), table, cancel).first;
    }

    // The row with this key as it is now, every column as an exact literal (text columns as their text).
    EngineChanges::Change capture(const std::string& table, EngineChanges::Kind kind, const std::vector<EngineChanges::Cell>& key, GCancellable* cancel) const {
        const auto session = connect(cancel);
        const auto shape = editShape(session.get(), table, cancel);
        if (!shape) throw std::runtime_error(table + " is no longer in " + keyspace + ".");
        const auto primary = shape->primaryKey();
        if (key.size() != primary.size()) throw std::runtime_error("Show the table's rows again before editing them.");
        EngineChanges::Change change;
        change.kind = kind;
        change.table = table;
        std::string where;
        for (size_t i = 0; i < primary.size(); ++i) {
            if (key[i].type == EngineChanges::Cell::Type::null)
                throw std::runtime_error("This row has no clustering value: it holds only its partition's static columns, so it can't be staged as a row.");
            try { where += (where.empty() ? "" : " AND ") + identifier(primary[i].name) + " = " + CqlEdits::literal(CqlEdits::edited(&key[i]), primary[i].type, shape->types); }
            catch (const CqlEdits::Problem&) { throw std::runtime_error("Show the table's rows again before editing them."); }
            change.key.emplace_back(primary[i].name, key[i]);
        }
        std::string select;
        for (const auto& c : shape->columns) select += (select.empty() ? "" : ", ") + std::string("toJson(") + identifier(c.name) + ")";
        const auto found = execute(session.get(), "SELECT " + select + " FROM " + identifier(keyspace) + "." + identifier(table) + " WHERE " + where, {}, {}, cancel);
        if (found.rows.rows.empty()) throw std::runtime_error("This row is no longer in the table. Read the table again.");
        for (size_t i = 0; i < shape->columns.size(); ++i) {
            const auto& c = shape->columns[i];
            try {
                const auto json = found.rows.isNull(0, i) ? std::nullopt : std::optional(found.rows.rows[0][i]);
                change.original.emplace_back(c.name, CqlEdits::cell(CqlEdits::editForm(CqlEdits::fromJson(json, c.type, shape->types), c.type), c.type));
            } catch (const CqlEdits::Problem& error) {
                throw std::runtime_error(c.name + "'s value couldn't be read back exactly (" + error.what() + "), so this row can't be staged.");
            }
        }
        {
            std::lock_guard guard(shapesLock);
            shapes[table] = *shape;
        }
        return change;
    }

    std::vector<EngineChanges::Statement> statements(const EngineChanges::Table& table, const EngineChanges::Change& change) const {
        return {{CqlEdits::statement(keyspace, knownShape(table.name), change), {}}};
    }

    std::string reviewValues(const EngineChanges::Table& table, const EngineChanges::Change& change) const {
        try { return CqlEdits::reviewValues(engine, knownShape(table.name), change); }
        catch (const std::exception&) { return change.reviewValues(); }
    }

    // Writes the changes in order, each one lightweight transaction at the read consistency with SERIAL (or LOCAL_SERIAL
    // for a LOCAL_ level) for its condition. The first conflict or error stops the batch with EngineChanges::PartialApply,
    // which says how many were written. A statement already sent is never abandoned: cancelling stops before the next one.
    void apply(const std::vector<EngineChanges::Change>& changes, GCancellable* cancel, const std::string& level = "LOCAL_ONE") const {
        using EngineChanges::PartialApply;
        if (changes.empty()) return;
        if (changes.size() > EngineChanges::batchLimit) throw PartialApply("Apply at most 1,000 changes in one batch. Nothing was written.", 0);
        size_t applied = 0;
        try {
            const auto session = connect(cancel);
            // The tables as they are now: one whose columns, kinds or types changed since staging stops the batch first.
            std::map<std::string, CqlEdits::Shape> now;
            for (const auto& change : changes) {
                if (now.contains(change.table)) continue;
                std::optional<CqlEdits::Shape> before;
                {
                    std::lock_guard guard(shapesLock);
                    if (const auto found = shapes.find(change.table); found != shapes.end()) before = found->second;
                }
                auto [table, shape] = inspect(session.get(), change.table, cancel);
                if (!table.readOnly.empty() || !shape) throw PartialApply(table.readOnly + " Nothing was written.", 0);
                const auto same = before && before->columns.size() == shape->columns.size() &&
                    std::ranges::equal(before->columns, shape->columns, [](const auto& a, const auto& b) { return a.name == b.name && a.kind == b.kind && a.typeName == b.typeName; });
                if (!same) throw PartialApply(change.table + " changed after the batch was staged. Discard the staged changes and read the table again. Nothing was written.", 0);
                now.emplace(change.table, *shape);
            }
            std::vector<std::string> statements;
            for (const auto& change : changes) {
                try { statements.push_back(CqlEdits::statement(keyspace, now.at(change.table), change)); }
                catch (const std::runtime_error& error) { throw PartialApply(std::string(error.what()) + " Nothing was written.", 0); }
            }
            const auto serial = level.starts_with("LOCAL_") ? CASS_CONSISTENCY_LOCAL_SERIAL : CASS_CONSISTENCY_SERIAL;
            for (size_t i = 0; i < changes.size(); ++i) {
                const auto& change = changes[i];
                const auto& shape = now.at(change.table);
                if (cancel && g_cancellable_is_cancelled(cancel)) throw PartialApply(CqlEdits::stopped(applied, changes.size()), applied);
                Handle<CassStatement, cass_statement_free> statement(cass_statement_new_n(statements[i].data(), statements[i].size(), 0), cass_statement_free);
                verify(cass_statement_set_consistency(statement.get(), consistency(level)));
                verify(cass_statement_set_serial_consistency(statement.get(), serial));
                Handle<CassRetryPolicy, cass_retry_policy_free> fallthrough(cass_retry_policy_fallthrough_new(), cass_retry_policy_free);
                verify(cass_statement_set_retry_policy(statement.get(), fallthrough.get()));
                Handle<CassFuture, cass_future_free> future(cass_session_execute(session.get(), statement.get()), cass_future_free);
                // Never abandoned once sent: the request timeout bounds the wait.
                cass_future_wait(future.get());
                if (const auto code = cass_future_error_code(future.get()); code != CASS_OK) {
                    const char* chars{};
                    size_t length{};
                    cass_future_error_message(future.get(), &chars, &length);
                    std::string detail = boundedText(chars, length);
                    while (!detail.empty() && detail.back() == '.') detail.pop_back();
                    if (code == CASS_ERROR_SERVER_UNAUTHORIZED) throw PartialApply(CqlEdits::denied(shape, change, i, changes.size(), detail), applied);
                    if (code == CASS_ERROR_SERVER_WRITE_TIMEOUT || code == CASS_ERROR_SERVER_READ_TIMEOUT || code == CASS_ERROR_LIB_REQUEST_TIMED_OUT)
                        throw PartialApply(CqlEdits::failed(shape, change, i, changes.size(),
                            "timed out waiting for the replicas, so it may or may not have been written: read the table before you apply it again (if it was written, its condition will refuse it)"), applied);
                    if (code == CASS_ERROR_SERVER_UNAVAILABLE)
                        throw PartialApply(CqlEdits::failed(shape, change, i, changes.size(),
                            "was not written: not enough replicas are up for " + level + "; choose a lower read consistency"), applied);
                    throw PartialApply(CqlEdits::failed(shape, change, i, changes.size(), "was refused by " + engine + ": " + detail), applied);
                }
                Handle<const CassResult, cass_result_free> result(cass_future_get_result(future.get()), cass_result_free);
                const auto row = result ? cass_result_first_row(result.get()) : nullptr;
                if (row) {
                    std::optional<size_t> appliedColumn;
                    std::vector<std::string> names;
                    for (size_t c = 0; c < cass_result_column_count(result.get()); ++c) {
                        const char* chars{};
                        size_t length{};
                        cass_result_column_name(result.get(), c, &chars, &length);
                        names.emplace_back(chars, length);
                        if (names.back() == "[applied]") appliedColumn = c;
                    }
                    cass_bool_t ok = cass_true;
                    if (appliedColumn) cass_value_get_bool(cass_row_get_column(row, *appliedColumn), &ok);
                    if (!ok) {
                        // What the checked columns hold now, as the server returned them with the refusal.
                        std::string current;
                        for (size_t c = 0; c < names.size(); ++c) {
                            const auto column = shape.find(names[c]);
                            if (c == *appliedColumn || !column || column->key()) continue;
                            current += (current.empty() ? "" : ", ") + names[c] + " = " + display(cass_row_get_column(row, c));
                        }
                        throw PartialApply(CqlEdits::conflict(shape, change, i, changes.size(), current), applied);
                    }
                }
                ++applied;
            }
        } catch (const PartialApply&) {
            throw;
        } catch (const DriverFailure& error) {
            throw PartialApply(std::string(error.code == CASS_ERROR_LIB_NO_HOSTS_AVAILABLE ? "Could not connect to " + engine : error.what()) + ". " +
                CqlEdits::written(applied) + " " + CqlEdits::kept(applied, changes.size()), applied);
        } catch (const std::exception& error) {
            std::string what = error.what();
            if (cancel && g_cancellable_is_cancelled(cancel)) throw PartialApply(CqlEdits::stopped(applied, changes.size()), applied);
            while (!what.empty() && what.back() == '.') what.pop_back();
            throw PartialApply(what + ". " + CqlEdits::written(applied) + " " + CqlEdits::kept(applied, changes.size()), applied);
        }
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
    CqlTrace::Trace trace(const std::string& source, GCancellable* cancel, const std::string& level = "LOCAL_ONE") const {
        validate(source);
        const auto session = connect(cancel);
        execute(session.get(), "USE " + identifier(keyspace), {}, {}, cancel);
        Handle<CassStatement, cass_statement_free> statement(cass_statement_new_n(source.data(), source.size(), 0), cass_statement_free);
        verify(cass_statement_set_consistency(statement.get(), consistency(level)));
        if (consistency(level) != CASS_CONSISTENCY_LOCAL_ONE) {
            Handle<CassRetryPolicy, cass_retry_policy_free> fallthrough(cass_retry_policy_fallthrough_new(), cass_retry_policy_free);
            verify(cass_statement_set_retry_policy(statement.get(), fallthrough.get()));
        }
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

    Page query(const std::string& source, const std::string& token, GCancellable* cancel, const std::string& level = "LOCAL_ONE") const {
        validate(source);
        const auto session = connect(cancel);
        execute(session.get(), "USE " + identifier(keyspace), {}, {}, cancel);
        return execute(session.get(), source, {}, token, cancel, consistency(level));
    }
};
