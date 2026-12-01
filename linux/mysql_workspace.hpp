#pragma once

#include "engine_uri.hpp"
#include "server_overview.hpp"
#include "mysql_health.hpp"
#include "mysql_plugins.hpp"
#include "mysql_search.hpp"
#include "mysql_extras.hpp"
#include "system_ca.hpp"

#include "database.hpp"
#include "engine_changes.hpp"

#include <gio/gio.h>
#include <mysql.h>
#include <charconv>
#include <regex>

class MySqlWorkspace {
public:
    struct Relation {
        std::string name, kind, engine;
        bool hasVersionHistory() const { return kind == "SYSTEM VERSIONED"; }
        bool hasTableMetadata() const { return kind == "BASE TABLE" || hasVersionHistory(); }
    };
    struct Overview { std::string engine, version; std::vector<Relation> relations; };
    struct VersionPair { size_t newer, older; std::string changes; };
    struct History {
        Result preview;
        std::vector<VersionPair> pairs;
        static Result difference(const Result& preview, const VersionPair& pair) {
            Result result;
            result.columns = {"Column", "Older value", "Newer value", "Preview"};
            for (size_t column = 0; column < pair.changes.size(); ++column) {
                if (pair.changes[column] != '1') continue;
                const auto& older = preview.rows[pair.older][column];
                const auto& newer = preview.rows[pair.newer][column];
                const bool oldNull = preview.isNull(pair.older, column), newNull = preview.isNull(pair.newer, column);
                result.rows.push_back({preview.columns[column], older, newer,
                    older == newer && oldNull == newNull ? "Changed beyond this preview" : ""});
                result.nullColumns.push_back({false, oldNull, newNull, false});
            }
            return result;
        }
    };

private:
    struct StatementError : std::runtime_error {
        const unsigned code;
        StatementError(unsigned code, const char* message) : std::runtime_error(message), code(code) {}
    };
    static constexpr int pageSize = 100;
    static constexpr int resultLimit = 2'000;
    std::string host, user, password, database;
    unsigned port = 3306;
    bool tls = false, local = false;

    class Connection {
        struct Library {
            Library() { if (mysql_library_init(0, nullptr, nullptr) != 0) throw std::runtime_error("Could not initialize MySQL."); }
            ~Library() { mysql_library_end(); }
        };
        struct Thread {
            Thread() {
                static const Library library;
                if (mysql_thread_init()) throw std::runtime_error("Could not initialize the MySQL worker.");
            }
            ~Thread() { mysql_thread_end(); }
        } thread;
        std::unique_ptr<MYSQL, decltype(&mysql_close)> handle{mysql_init(nullptr), mysql_close};
        GCancellable* cancellation;

        void checkpoint() const {
            if (cancellation && g_cancellable_is_cancelled(cancellation))
                throw std::runtime_error("SQL operation stopped.");
        }

    public:
        // A browsing connection runs in a read-only transaction. A write connection (write = true) is only ever opened
        // to apply a reviewed batch: found-rows semantics, so an UPDATE that sets a value it already has still counts
        // as one row; byte-exact comparisons; short lock waits; and one transaction for the batch.
        Connection(const MySqlWorkspace& workspace, GCancellable* cancellation, bool write = false) : cancellation(cancellation) {
            checkpoint();
            if (!handle) throw std::runtime_error("Could not initialize the MySQL connection.");
            const unsigned connectTimeout = 8, ioTimeout = 10, protocol = MYSQL_PROTOCOL_TCP, disabled = 0;
            const unsigned mode = workspace.tls ? SSL_MODE_VERIFY_IDENTITY : SSL_MODE_DISABLED;
            const bool retrieveKey = workspace.local && !workspace.tls;
            const char* charset = "utf8mb4";
            if (mysql_options(handle.get(), MYSQL_OPT_CONNECT_TIMEOUT, &connectTimeout) != 0 ||
                mysql_options(handle.get(), MYSQL_OPT_READ_TIMEOUT, &ioTimeout) != 0 ||
                mysql_options(handle.get(), MYSQL_OPT_WRITE_TIMEOUT, &ioTimeout) != 0 ||
                mysql_options(handle.get(), MYSQL_OPT_PROTOCOL, &protocol) != 0 ||
                mysql_options(handle.get(), MYSQL_OPT_LOCAL_INFILE, &disabled) != 0 ||
                mysql_options(handle.get(), MYSQL_OPT_SSL_MODE, &mode) != 0 ||
                mysql_options(handle.get(), MYSQL_OPT_GET_SERVER_PUBLIC_KEY, &retrieveKey) != 0 ||
                mysql_options(handle.get(), MYSQL_SET_CHARSET_NAME, charset) != 0 ||
                (workspace.tls && systemCABundle() && mysql_options(handle.get(), MYSQL_OPT_SSL_CA, systemCABundle()) != 0))
                throw std::runtime_error("Could not configure the MySQL connection.");
            if (!mysql_real_connect(handle.get(), workspace.host.c_str(), workspace.user.c_str(), workspace.password.c_str(),
                workspace.database.c_str(), workspace.port, nullptr, write ? CLIENT_FOUND_ROWS : 0))
                throw std::runtime_error("Could not connect. Check the database, credentials, TLS and permissions.");
            execute("SET SESSION TRANSACTION ISOLATION LEVEL READ COMMITTED");
            if (!write) {
                execute("START TRANSACTION READ ONLY");
                return;
            }
            execute("SET NAMES utf8mb4 COLLATE utf8mb4_bin");
            execute("SET SESSION innodb_lock_wait_timeout = 5");
            // MariaDB can stop a statement that runs too long; MySQL's max_execution_time covers only SELECT.
            if (std::string_view(mysql_get_server_info(handle.get())).find("MariaDB") != std::string_view::npos)
                execute("SET SESSION max_statement_time = 30");
            execute("START TRANSACTION");
        }

        // Ends a write transaction that failed, whether or not the operation was stopped.
        void rollback() const noexcept {
            static constexpr std::string_view statement = "ROLLBACK";
            mysql_real_query(handle.get(), statement.data(), statement.size());
        }

        // One prepared statement with string parameters (nullopt binds SQL NULL); returns the rows it matched.
        long long run(const std::string& sql, const std::vector<std::optional<std::string>>& parameters) const {
            checkpoint();
            std::unique_ptr<MYSQL_STMT, decltype(&mysql_stmt_close)> statement(mysql_stmt_init(handle.get()), mysql_stmt_close);
            if (!statement) throw std::runtime_error("Could not prepare a MySQL statement.");
            if (mysql_stmt_prepare(statement.get(), sql.data(), sql.size()) != 0)
                throw StatementError(mysql_stmt_errno(statement.get()), mysql_stmt_error(statement.get()));
            using NullFlag = std::remove_pointer_t<decltype(MYSQL_BIND::is_null)>;
            std::vector<MYSQL_BIND> binds(parameters.size());
            std::vector<unsigned long> lengths(parameters.size());
            std::unique_ptr<NullFlag[]> nulls(new NullFlag[parameters.size() + 1]{});
            for (size_t i = 0; i < parameters.size(); ++i) {
                auto& bind = binds[i];
                bind.buffer_type = MYSQL_TYPE_STRING;
                nulls[i] = !parameters[i];
                if (parameters[i]) {
                    bind.buffer = const_cast<char*>(parameters[i]->data());
                    bind.buffer_length = lengths[i] = static_cast<unsigned long>(parameters[i]->size());
                }
                bind.length = &lengths[i];
                bind.is_null = &nulls[i];
            }
            if (!binds.empty() && mysql_stmt_bind_param(statement.get(), binds.data()))
                throw StatementError(mysql_stmt_errno(statement.get()), mysql_stmt_error(statement.get()));
            if (mysql_stmt_execute(statement.get()) != 0)
                throw StatementError(mysql_stmt_errno(statement.get()), mysql_stmt_error(statement.get()));
            return static_cast<long long>(mysql_stmt_affected_rows(statement.get()));
        }

        // Rows exactly as the server sends them, without the grid's limits: for originals that must compare equal.
        std::vector<std::vector<std::optional<std::string>>> exact(const std::string& sql, size_t limit) const {
            execute(sql);
            std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)> response(mysql_store_result(handle.get()), mysql_free_result);
            if (!response) throw std::runtime_error(mysql_error(handle.get()));
            std::vector<std::vector<std::optional<std::string>>> output;
            const auto count = mysql_num_fields(response.get());
            while (auto row = mysql_fetch_row(response.get())) {
                if (output.size() == limit) break;
                const auto lengths = mysql_fetch_lengths(response.get());
                auto& values = output.emplace_back();
                for (unsigned column = 0; column < count; ++column)
                    values.push_back(row[column] ? std::optional(std::string(row[column], lengths[column])) : std::nullopt);
            }
            return output;
        }

        void execute(const std::string& sql) const {
            checkpoint();
            if (mysql_real_query(handle.get(), sql.data(), sql.size()) != 0)
                throw StatementError(mysql_errno(handle.get()), mysql_error(handle.get()));
        }

        std::string literal(std::string_view input) const {
            std::string escaped(input.size() * 2 + 1, '\0');
            const auto length = mysql_real_escape_string_quote(handle.get(), escaped.data(), input.data(), input.size(), '\'');
            if (length >= escaped.size()) throw std::runtime_error("Could not bind a MySQL identifier.");
            escaped.resize(length);
            return "'" + escaped + "'";
        }

        // hidden: the last columns are a row's key for staged edits; they go to the row's snapshot, not the grid.
        Result rows(const std::string& sql, size_t limit, size_t textLimit = 4000, size_t hidden = 0) const {
            execute(sql);
            std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)> response(mysql_use_result(handle.get()), mysql_free_result);
            if (!response) throw std::runtime_error(mysql_error(handle.get()));
            Result output;
            const auto count = mysql_num_fields(response.get());
            const auto fields = mysql_fetch_fields(response.get());
            for (unsigned int column = 0; column + hidden < count; ++column) output.columns.emplace_back(fields[column].name);
            while (auto row = mysql_fetch_row(response.get())) {
                checkpoint();
                if (output.rows.size() == limit) { output.truncated = true; return output; }
                auto lengths = mysql_fetch_lengths(response.get());
                std::vector<std::string> values;
                std::vector<bool> nulls;
                for (unsigned int column = 0; column < count; ++column) {
                    nulls.push_back(row[column] == nullptr);
                    if (!row[column]) { values.emplace_back("NULL"); continue; }
                    const auto type = fields[column].type;
                    const bool binary = fields[column].charsetnr == 63 &&
                        (type == MYSQL_TYPE_BIT || type == MYSQL_TYPE_BLOB || type == MYSQL_TYPE_TINY_BLOB ||
                        type == MYSQL_TYPE_MEDIUM_BLOB || type == MYSQL_TYPE_LONG_BLOB || type == MYSQL_TYPE_STRING ||
                        type == MYSQL_TYPE_VAR_STRING || type == MYSQL_TYPE_VARCHAR || type == MYSQL_TYPE_GEOMETRY);
                    const auto length = lengths[column];
                    if (binary) {
                        constexpr char hex[] = "0123456789ABCDEF";
                        std::string display = "X'";
                        for (size_t i = 0; i < std::min<size_t>(length, 32); ++i) {
                            const auto byte = static_cast<unsigned char>(row[column][i]);
                            display += hex[byte >> 4]; display += hex[byte & 15];
                        }
                        values.push_back(display + "'" + (length > 32 ? "…" : "") + " · " + std::to_string(length) + " bytes");
                    } else {
                        auto visible = std::min<size_t>(length, textLimit);
                        while (visible < length && visible > 0 && (static_cast<unsigned char>(row[column][visible]) & 0xc0) == 0x80)
                            --visible;
                        std::string text(row[column], visible);
                        for (size_t index = 0; (index = text.find('\0', index)) != std::string::npos; index += 2)
                            text.replace(index, 1, "\\0");
                        std::unique_ptr<char, decltype(&g_free)> valid(g_utf8_make_valid(text.data(), text.size()), g_free);
                        values.push_back(std::string(valid.get()) + (visible < length ? "…" : ""));
                    }
                }
                if (hidden > 0 && hidden <= count) {
                    std::vector<EngineChanges::Cell> key;
                    for (auto column = count - static_cast<unsigned>(hidden); column < count; ++column)
                        key.push_back(row[column] ? EngineChanges::Cell::text(std::string(row[column], lengths[column])) : EngineChanges::Cell::null());
                    output.snapshots.push_back(EngineChanges::Cell::encode(key));
                    values.resize(count - hidden);
                    nulls.resize(count - hidden);
                }
                output.rows.push_back(std::move(values));
                output.nullColumns.push_back(std::move(nulls));
            }
            if (mysql_errno(handle.get()) != 0) throw std::runtime_error(mysql_error(handle.get()));
            return output;
        }
    };

    static std::string identifier(std::string_view input) {
        std::string value = "`";
        for (char ch : input) { if (ch == '`') value += '`'; value += ch; }
        return value + '`';
    }

public:
    explicit MySqlWorkspace(const std::string& source) {
        std::unique_ptr<GUri, decltype(&g_uri_unref)> uri(g_uri_parse(source.c_str(), G_URI_FLAGS_HAS_PASSWORD, nullptr), g_uri_unref);
        if (!uri || !g_uri_get_scheme(uri.get()) || !g_uri_get_host(uri.get()) || !*g_uri_get_host(uri.get()) ||
            g_uri_get_port(uri.get()) == 0 || g_uri_get_fragment(uri.get()))
            throw std::invalid_argument("Enter a mysql:// or mariadb:// connection URI.");
        const std::string_view scheme = g_uri_get_scheme(uri.get());
        auto option = g_uri_get_query(uri.get());
        const std::string_view setting = option ? option : "";
        if ((scheme != "mysql" && scheme != "mariadb") ||
            (option && setting != "tls=verify-full" && setting != "tls=disable"))
            throw std::invalid_argument("Use a mysql:// or mariadb:// URI with an optional TLS setting.");
        const std::string_view path = g_uri_get_path(uri.get());
        const auto username = g_uri_get_user(uri.get());
        if (path.size() < 2 || path[0] != '/' || path.find('/', 1) != std::string_view::npos || !username || !*username)
            throw std::invalid_argument("Include one valid database name and username in the URI.");
        host = g_uri_get_host(uri.get());
        std::unique_ptr<GInetAddress, decltype(&g_object_unref)> ip(g_inet_address_new_from_string(host.c_str()), g_object_unref);
        local = g_ascii_strcasecmp(host.c_str(), "localhost") == 0 || (ip && g_inet_address_get_is_loopback(ip.get()));
        if (setting == "tls=disable" && !local) throw std::invalid_argument("Use verified TLS for a remote MySQL or MariaDB server.");
        tls = setting == "tls=verify-full" || !local;
        if (const auto target = g_uri_get_port(uri.get()); target > 0) port = target;
        user = username;
        if (const auto secret = g_uri_get_password(uri.get())) password = secret;
        database = path.substr(1);
    }

    // Saved connections (README, Saved connections): split with this class's own URI parser.
    static SplitAddress splitPassword(const std::string& address) {
        const MySqlWorkspace parsed(address);
        return EngineUri::split(address);
    }
    static std::string withPassword(const std::string& address, const std::string& password) {
        return EngineUri::withPassword(address, password);
    }
    static bool signsIn(const std::string& address) { return EngineUri::signsIn(address); }

    std::string identity() const {
        return (host.find(':') != std::string::npos ? "[" + host + "]" : host) + ":" + std::to_string(port) + "/" + database;
    }

    Overview discover(GCancellable* cancel) const {
        Connection connection(*this, cancel);
        auto catalog = connection.rows("SELECT table_name,table_type,coalesce(engine,'') FROM information_schema.tables "
            "WHERE table_schema = " + connection.literal(database) + " ORDER BY table_type,table_name", 10'000);
        auto version = connection.rows("SELECT VERSION()", 1).rows.at(0).at(0);
        Overview result{version.find("MariaDB") != std::string::npos ? "MariaDB" : "MySQL", std::move(version), {}};
        for (auto& row : catalog.rows) result.relations.push_back({std::move(row[0]), std::move(row[1]), std::move(row[2])});
        return result;
    }

    Result structure(const Relation& relation, GCancellable* cancel) const {
        Connection connection(*this, cancel);
        return connection.rows("SELECT column_name AS `Column`,column_type AS `Type`,is_nullable AS `Nullable`,"
            "column_default AS `Default`,column_key AS `Key`,extra AS `Extra`,generation_expression AS `Expression` "
            "FROM information_schema.columns WHERE table_schema = " + connection.literal(database) +
            " AND table_name = " + connection.literal(relation.name) + " ORDER BY ordinal_position", resultLimit);
    }

    Result indexes(const Relation& relation, GCancellable* cancel) const {
        Connection connection(*this, cancel);
        return connection.rows("SHOW INDEX FROM " + identifier(database) + "." + identifier(relation.name), resultLimit);
    }

    Result foreignKeys(const Relation& relation, GCancellable* cancel) const {
        Connection connection(*this, cancel);
        return connection.rows(R"sql(
            SELECT k.constraint_name AS `Constraint`, k.ordinal_position AS `Position`, k.column_name AS `Column`,
                   k.referenced_table_schema AS `Target schema`, k.referenced_table_name AS `Target table`,
                   k.referenced_column_name AS `Target column`, r.update_rule AS `On update`, r.delete_rule AS `On delete`
            FROM information_schema.key_column_usage k
            LEFT JOIN information_schema.referential_constraints r
              ON CAST(r.constraint_schema AS BINARY) = CAST(k.constraint_schema AS BINARY)
             AND CAST(r.table_name AS BINARY) = CAST(k.table_name AS BINARY)
             AND CAST(r.constraint_name AS BINARY) = CAST(k.constraint_name AS BINARY)
            WHERE CAST(k.table_schema AS BINARY) = CAST(DATABASE() AS BINARY)
              AND CAST(k.table_name AS BINARY) = CAST()sql" + connection.literal(relation.name) + R"sql( AS BINARY)
              AND k.referenced_table_name IS NOT NULL
            ORDER BY CAST(k.constraint_name AS BINARY), k.ordinal_position
            LIMIT 2001
            )sql", resultLimit);
    }

    Result browse(const Relation& relation, unsigned page, GCancellable* cancel) const {
        Connection connection(*this, cancel);
        const auto keys = connection.rows("SELECT column_name FROM information_schema.statistics WHERE table_schema = " +
            connection.literal(database) + " AND table_name = " + connection.literal(relation.name) +
            " AND index_name = 'PRIMARY' ORDER BY seq_in_index", 100);
        std::string order;
        for (const auto& key : keys.rows) order += std::string(order.empty() ? " ORDER BY " : ", ") + "t." + identifier(key[0]);
        // Each row carries its key in the exact form staged edits re-read it by (README, MySQL row edits).
        EngineChanges::Table table;
        try { table = describe(connection, relation.name); }
        catch (const std::runtime_error&) {}  // rows without keys: the table stays browsable, edits say why
        std::string extra;
        if (table.keyed())
            for (const auto& name : table.key) extra += ", " + exactForm(*table.column(name), "t.");
        return connection.rows("SELECT t.*" + extra + " FROM " + identifier(database) + "." + identifier(relation.name) + " AS t" + order +
            " LIMIT 101 OFFSET " + std::to_string(static_cast<uint64_t>(page) * pageSize), pageSize, 4000, table.keyed() ? table.key.size() : 0);
    }

    static void validate(std::string_view text, std::string_view mode) {
        const auto invalid = std::invalid_argument("Run one read-only MySQL or MariaDB SELECT statement.");
        if (text.empty() || text.size() > 128 * 1024 || text.find('\0') != std::string_view::npos) throw invalid;
        static const std::set<std::string_view> blocked{
            "INTO", "LOCK", "UPDATE", "DELETE", "INSERT", "REPLACE", "CREATE", "ALTER", "DROP", "LOAD", "CALL",
            "SET", "GRANT", "REVOKE", "TRUNCATE", "HANDLER", "KILL", "USE", "ANALYZE", "OPTIMIZE", "REPAIR",
            "GET_LOCK", "RELEASE_LOCK", "RELEASE_ALL_LOCKS", "LOAD_FILE"
        };
        auto wordCharacter = [](unsigned char c) { return g_ascii_isalnum(c) || c == '_' || c == '$' || c >= 128; };
        bool begins = false, read = false, ended = false;
        int depth = 0;
        for (size_t i = 0; i < text.size();) {
            const auto c = text[i];
            const auto remaining = text.substr(i);
            if (c == ' ' || c == '\v' || g_ascii_isspace(c)) { ++i; continue; }
            if (c == '#' || (remaining.starts_with("--") &&
                (remaining.size() == 2 || static_cast<unsigned char>(remaining[2]) <= ' ' || remaining[2] == 127))) {
                const auto next = text.find_first_of("\r\n", i);
                i = next == std::string_view::npos ? text.size() : next;
                continue;
            }
            if (remaining.starts_with("/*")) {
                if (remaining.starts_with("/*!") || remaining.starts_with("/*+") ||
                    g_ascii_strncasecmp(remaining.data(), "/*M!", std::min<size_t>(remaining.size(), 4)) == 0) throw invalid;
                const auto end = text.find("*/", i + 2);
                if (end == std::string_view::npos) throw invalid;
                i = end + 2;
                continue;
            }
            if (ended || remaining.starts_with(":=")) throw invalid;
            if (c == ';') { ended = true; ++i; continue; }
            if (c == '\'' || c == '"' || c == '`') {
                if (!begins) throw invalid;
                const bool escapes = mode.find("NO_BACKSLASH_ESCAPES") == std::string_view::npos &&
                    (c == '\'' || (c == '"' && mode.find("ANSI_QUOTES") == std::string_view::npos));
                bool closed = false;
                for (++i; i < text.size();) {
                    if (escapes && text[i] == '\\') { i += 2; continue; }
                    if (text[i++] != c) continue;
                    if (i < text.size() && text[i] == c) { ++i; continue; }
                    closed = true;
                    break;
                }
                if (!closed) throw invalid;
                continue;
            }
            if (wordCharacter(c)) {
                const auto start = i++;
                while (i < text.size() && wordCharacter(text[i])) ++i;
                auto word = std::string(text.substr(start, i - start));
                std::ranges::transform(word, word.begin(), [](char value) { return g_ascii_toupper(value); });
                if ((!begins && word != "SELECT" && word != "WITH") || blocked.contains(word)) throw invalid;
                begins = true;
                if (depth == 0 && word == "SELECT") read = true;
                continue;
            }
            if (!begins) throw invalid;
            if (c == '(') ++depth;
            if (c == ')' && --depth < 0) throw invalid;
            ++i;
        }
        if (!read || depth != 0) throw invalid;
    }

    // The system-period columns of a versioned table: from information_schema on MariaDB 11.4+, else from SHOW CREATE TABLE
    // (ROW_START and ROW_END when the period is implicit). predicate selects the table's rows in information_schema.columns.
    static std::pair<std::string, std::string> systemPeriod(const Connection& connection, const std::string& table, const std::string& predicate) {
        std::string start, end;
        try {
            const auto period = connection.rows("SELECT COLUMN_NAME, IS_SYSTEM_TIME_PERIOD_START, IS_SYSTEM_TIME_PERIOD_END "
                "FROM information_schema.columns" + predicate +
                " AND (IS_SYSTEM_TIME_PERIOD_START = 'YES' OR IS_SYSTEM_TIME_PERIOD_END = 'YES')", 2);
            for (const auto& row : period.rows) {
                if (row[1] == "YES") start = row[0];
                if (row[2] == "YES") end = row[0];
            }
            if (start.empty() != end.empty()) throw std::runtime_error("This account cannot read both system-period columns.");
        } catch (const StatementError& error) {
            if (error.code != 1054) throw;
        }
        // The absence of visible flags may mean implicit periods or column-level grants.
        if (start.empty()) {
            Result definition;
            try { definition = connection.rows("SHOW CREATE TABLE " + table, 1, 1024 * 1024); }
            catch (const StatementError& error) {
                if (error.code == 1044 || error.code == 1142 || error.code == 1143)
                    throw std::runtime_error("This account cannot verify the system-period columns.");
                throw;
            }
            if (definition.rows.empty() || definition.rows[0].size() < 2 || definition.rows[0][1].ends_with("…"))
                throw std::runtime_error("MariaDB did not return the complete versioned table definition.");
            const std::string token = R"expr((?:\x60(?:[^\x60\r\n]|\x60\x60){1,128}\x60|"(?:[^"\r\n]|""){1,128}"|[^\x60"\s,()]{1,128}))expr";
            static const std::regex period("^[ \t]*PERIOD[ \t]+FOR[ \t]+SYSTEM_TIME[ \t]*\\([ \t]*(" + token +
                ")[ \t]*,[ \t]*(" + token + ")[ \t]*\\)[ \t]*,?[ \t]*\\r?$",
                std::regex::icase | std::regex_constants::multiline);
            std::smatch names;
            const auto unquote = [](const std::string& value) {
                const char delimiter = value.front();
                if (delimiter != '\x60' && delimiter != '"') return value;
                std::string result;
                for (size_t i = 1; i + 1 < value.size(); ++i) {
                    result += value[i];
                    if (value[i] == delimiter) ++i;
                }
                return result;
            };
            const bool explicitPeriod = std::regex_search(definition.rows[0][1], names, period);
            if (!explicitPeriod && definition.rows[0][1].find("PERIOD FOR SYSTEM_TIME") != std::string::npos)
                throw std::runtime_error("MariaDB returned an unrecognized system-period definition.");
            start = explicitPeriod ? unquote(names[1].str()) : "ROW_START";
            end = explicitPeriod ? unquote(names[2].str()) : "ROW_END";
        }
        return {start, end};
    }

    History versionHistory(const Relation& relation, GCancellable* cancel) const {
        if (!relation.hasVersionHistory()) throw std::invalid_argument("Select a MariaDB system-versioned table.");
        Connection connection(*this, cancel);
        const auto table = identifier(database) + "." + identifier(relation.name);
        const auto predicate = " WHERE CAST(TABLE_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY) AND CAST(TABLE_NAME AS BINARY) = CAST(" +
            connection.literal(relation.name) + " AS BINARY)";
        const auto systemPeriodNames = systemPeriod(connection, table, predicate);
        const auto& start = systemPeriodNames.first;
        const auto& end = systemPeriodNames.second;
        const auto columns = connection.rows("SELECT COLUMN_NAME FROM information_schema.columns" + predicate +
            " AND EXTRA NOT LIKE '%INVISIBLE%' ORDER BY ORDINAL_POSITION", 4096);
        std::vector<std::string> fields;
        std::string visible;
        for (const auto& row : columns.rows) {
            if (row[0] == start || row[0] == end) continue;
            fields.push_back(row[0]);
            visible += "t." + identifier(row[0]) + ", ";
        }
        const auto from = "t." + identifier(start), until = "t." + identifier(end);
        const auto keys = connection.rows("SELECT COLUMN_NAME FROM information_schema.statistics" + predicate +
            " AND INDEX_NAME = 'PRIMARY' ORDER BY SEQ_IN_INDEX", 4096);
        std::string partition, outerPartition;
        std::string sourceOrder = from + " DESC, " + until + " DESC";
        bool completeKey = true;
        for (const auto& row : keys.rows) {
            if (row[0] == start || row[0] == end) continue;
            const auto field = std::ranges::find(fields, row[0]);
            if (field == fields.end()) {
                completeKey = false;
                break;
            }
            if (!partition.empty()) {
                partition += ", ";
                outerPartition += ", ";
            }
            const auto alias = "v" + std::to_string(field - fields.begin());
            partition += "CAST(" + alias + " AS BINARY)";
            outerPartition += "CAST(numbered." + alias + " AS BINARY)";
            sourceOrder += ", CAST(t." + identifier(*field) + " AS BINARY)";
        }
        if (!completeKey || partition.empty() || fields.size() > 4000) {
            return {connection.rows("SELECT " + visible + from + " AS 'Valid from', " + until + " AS 'Valid until' FROM " + table +
                " FOR SYSTEM_TIME ALL AS t ORDER BY " + from + " DESC, " + until + " DESC LIMIT 101", 100), {}};
        }
        std::string source, output, flags;
        for (size_t index = 0; index < fields.size(); ++index) {
            const auto alias = "v" + std::to_string(index);
            source += "t." + identifier(fields[index]) + " AS " + alias + ", ";
            output += alias + " AS " + identifier(fields[index]) + ", ";
            if (index > 0) flags += ", ";
            const auto bytes = "CAST(" + alias + " AS BINARY)";
            flags += "IF(" + bytes + " <=> LEAD(" + bytes + ") OVER versions_of_key, '0', '1')";
        }
        const auto order = "period_start DESC, period_end DESC, " + partition;
        History result;
        result.preview = connection.rows("WITH preview AS (SELECT " + source + from + " AS period_start, " + until +
            " AS period_end FROM " + table + " FOR SYSTEM_TIME ALL AS t ORDER BY " + sourceOrder + " LIMIT 101), "
            "numbered AS (SELECT preview.*, ROW_NUMBER() OVER (ORDER BY " + order + ") AS row_number_in_preview FROM preview) "
            "SELECT " + output + "period_start AS 'Valid from', period_end AS 'Valid until', "
            "LEAD(numbered.row_number_in_preview) OVER versions_of_key AS older_row, CONCAT(" + flags + ") AS changed_fields FROM numbered "
            "WINDOW versions_of_key AS (PARTITION BY " + outerPartition +
            " ORDER BY numbered.row_number_in_preview) ORDER BY numbered.row_number_in_preview", 100);
        const auto width = fields.size() + 2;
        for (size_t index = 0; index < result.preview.rows.size(); ++index) {
            auto& row = result.preview.rows[index];
            size_t older = 0;
            const auto text = std::string_view(row[width]);
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), older);
            if (parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && older > index + 1 &&
                older <= result.preview.rows.size() && row[width + 1].size() == fields.size())
                result.pairs.push_back({index, older - 1, std::move(row[width + 1])});
            row.resize(width);
            result.preview.nullColumns[index].resize(width);
        }
        result.preview.columns.resize(width);
        return result;
    }

    Result statementDigests(GCancellable* cancel) const {
        Connection connection(*this, cancel);
        try {
            const auto enabled = connection.rows("SELECT @@performance_schema", 1);
            if (enabled.rows.empty() || (enabled.rows[0][0] != "1" && enabled.rows[0][0] != "ON"))
                throw std::runtime_error("Performance Schema is disabled on this server.");
            return connection.rows(R"SQL(
                SELECT DIGEST_TEXT AS 'Normalized statement', COUNT_STAR AS 'Calls',
                       ROUND(SUM_TIMER_WAIT / 1000000000.0, 3) AS 'Total ms',
                       ROUND(AVG_TIMER_WAIT / 1000000000.0, 3) AS 'Average ms',
                       SUM_ROWS_EXAMINED AS 'Rows examined', SUM_ERRORS AS 'Errors', LAST_SEEN AS 'Last seen'
                FROM performance_schema.events_statements_summary_by_digest
                WHERE CAST(SCHEMA_NAME AS BINARY) = CAST(DATABASE() AS BINARY)
                  AND DIGEST IS NOT NULL AND DIGEST_TEXT IS NOT NULL
                ORDER BY SUM_TIMER_WAIT DESC, DIGEST
                LIMIT 101
            )SQL", 100);
        } catch (const StatementError& error) {
            switch (error.code) {
            case 1044: case 1142: case 1143: case 1227:
                throw std::runtime_error("This account cannot read statement digests. Ask for SELECT on performance_schema.events_statements_summary_by_digest.");
            case 1109: case 1146: case 1193:
                throw std::runtime_error("This server does not expose Performance Schema statement digests.");
            default:
                throw;
            }
        }
    }

    // Reads the server's health instrumentation (README, MySQL and MariaDB health). Each part is read on its own, so a
    // missing privilege or a server with performance_schema off costs only that part, with the reason in its note.
    MySqlHealth::Reading health(GCancellable* cancel) const {
        Connection connection(*this, cancel);
        MySqlHealth::Reading reading;
        auto part = [&](const std::function<void()>& read) -> std::string {
            try { read(); return ""; }
            catch (const StatementError& error) {
                // 1044, 1142, 1143: no access to the database, table or column; 1227: a privilege such as PROCESS is missing.
                if (error.code == 1044 || error.code == 1142 || error.code == 1143 || error.code == 1227)
                    return std::string("This account can't read it: ") + error.what();
                return error.what();
            }
        };
        for (const auto& row : connection.rows(R"SQL(
            SHOW GLOBAL STATUS WHERE Variable_name IN ('Innodb_buffer_pool_read_requests','Innodb_buffer_pool_reads','Select_scan',
              'Select_full_join','Created_tmp_tables','Created_tmp_disk_tables','Slow_queries')
        )SQL", 20).rows) {
            if (row.size() < 2) continue;
            std::string key = row[0];
            for (auto& c : key) c = static_cast<char>(g_ascii_tolower(c));
            reading.status[key] = row[1];
        }
        const auto enabled = connection.rows("SELECT @@performance_schema", 1);
        reading.performanceSchema = !enabled.rows.empty() && (enabled.rows[0][0] == "1" || enabled.rows[0][0] == "ON");
        const std::string off = "performance_schema is off on this server, so there are no statement or index statistics. Start the server with performance_schema=ON to collect them.";
        auto number = [](const std::string& text) { return ServerFacts::number(text).value_or(0); };
        if (reading.performanceSchema) {
            reading.digestNote = part([&] {
                std::vector<MySqlHealth::Digest> digests;
                for (const auto& row : connection.rows(MySqlHealth::digestQuery, 50, 20000).rows)
                    digests.push_back({row[0], row[1], static_cast<long long>(number(row[2])), number(row[3]), number(row[4]),
                        static_cast<long long>(number(row[5])), static_cast<long long>(number(row[6])), static_cast<long long>(number(row[7])),
                        static_cast<long long>(number(row[8])), static_cast<long long>(number(row[9]))});
                reading.digests = std::move(digests);
            });
            reading.unusedNote = part([&] { reading.unused = connection.rows(MySqlHealth::unusedIndexQuery, 200); });
            reading.tableIoNote = part([&] {
                Result table = Figures::table({"Schema", "Table", "Reads", "Writes", "Time"});
                for (const auto& row : connection.rows(MySqlHealth::tableIoQuery, 25).rows)
                    Figures::addRow(table, {row[0], row[1], MySqlHealth::grouped(static_cast<long long>(number(row[2]))),
                        MySqlHealth::grouped(static_cast<long long>(number(row[3]))), MySqlHealth::picos(number(row[4]))});
                reading.tableIo = std::move(table);
            });
        } else reading.digestNote = reading.unusedNote = reading.tableIoNote = off;
        reading.indexNote = part([&] {
            std::vector<MySqlHealth::IndexColumn> columns;
            for (const auto& row : connection.rows(MySqlHealth::indexColumnsQuery, 20000).rows)
                columns.push_back({row[0], row[1], row[2], row[3] == "0", static_cast<int>(number(row[4])), row[5],
                    static_cast<long long>(number(row[6])), row[7]});
            reading.indexes = std::move(columns);
        });
        const auto version = connection.rows("SELECT VERSION()", 1);
        const bool mariaDb = !version.rows.empty() && version.rows[0][0].find("MariaDB") != std::string::npos;
        reading.lockNote = part([&] { reading.lockWaits = connection.rows(mariaDb ? MySqlHealth::mariaDbLockWaitQuery : MySqlHealth::mySqlLockWaitQuery, 50); });
        reading.innodbNote = part([&] {
            const auto status = connection.rows("SHOW ENGINE INNODB STATUS", 1, 1'000'000);
            if (!status.rows.empty() && status.rows[0].size() > 2) reading.innodbStatus = status.rows[0][2];
        });
        if (!reading.innodbNote.empty()) reading.innodbNote = "The latest deadlock needs the PROCESS privilege. " + reading.innodbNote;
        return reading;
    }

    // Plugins, storage engines and components (README, MySQL plugins). MariaDB lists the plugins it could load too;
    // components need SELECT on mysql.component, and their absence is noted rather than failing the view.
    MySqlPlugins::Reading plugins(GCancellable* cancel) const {
        Connection connection(*this, cancel);
        MySqlPlugins::Reading reading;
        const auto version = connection.rows("SELECT VERSION()", 1);
        reading.version = version.rows.empty() ? "" : version.rows[0][0];
        reading.mariaDb = reading.version.find("MariaDB") != std::string::npos;
        reading.listsAvailable = reading.mariaDb;
        for (const auto& row : connection.rows(MySqlPlugins::pluginQuery(reading.mariaDb), 2000).rows)
            reading.plugins.push_back({row[0], row[1], row[2], row[3], row[4], row[5], row[6], row[7], row[8], row[9]});
        try { reading.engines = connection.rows(MySqlPlugins::engineQuery, 100); }
        catch (const StatementError& error) { reading.engineNote = error.what(); }
        if (!reading.mariaDb) {
            try { reading.components = connection.rows(MySqlPlugins::componentQuery, 200); }
            catch (const StatementError& error) {
                if (error.code != 1142 && error.code != 1044 && error.code != 1146) throw;
                reading.componentNote = error.code == 1146 ? "This server has no component table." : "Listing components needs SELECT on mysql.component for this account.";
            }
        }
        return reading;
    }

    // FULLTEXT indexes, VECTOR columns with their vector index and distance, and primary keys for labels (README, MySQL search).
    MySqlSearch::Reading searchTargets(GCancellable* cancel) const {
        Connection connection(*this, cancel);
        MySqlSearch::Reading reading;
        const auto version = connection.rows("SELECT VERSION()", 1);
        reading.version = version.rows.empty() ? "" : version.rows[0][0];
        reading.mariaDb = reading.version.find("MariaDB") != std::string::npos;
        reading.vectorNote = MySqlSearch::vectorSupport(reading.version, reading.mariaDb);
        for (const auto& row : connection.rows(MySqlSearch::fullTextQuery, 200).rows) reading.fullTexts.push_back({row[0], row[1], MySqlSearch::lines(row[2])});
        std::map<std::string, std::string> created;
        for (const auto& row : connection.rows(MySqlSearch::vectorQuery, 200).rows) {
            std::string distance;
            if (!row[3].empty()) {
                if (!created.contains(row[0])) {
                    const auto shown = connection.rows("SHOW CREATE TABLE " + identifier(row[0]), 1, 1'000'000);
                    created[row[0]] = shown.rows.empty() || shown.rows[0].size() < 2 ? "" : shown.rows[0][1];
                }
                distance = MySqlSearch::indexDistance(created[row[0]], row[3]);
            }
            reading.vectors.push_back({row[0], row[1], MySqlSearch::dimensions(row[2]), row[3], distance});
        }
        for (const auto& row : connection.rows(MySqlSearch::keyQuery, 10000).rows) reading.keys[row[0]] = MySqlSearch::lines(row[1]);
        return reading;
    }

    // A hit from a search row: the score first, then the shown columns, then the label columns.
    static SearchHits::Hit searchHit(const Result& rows, size_t row, size_t shown, size_t labels, const std::vector<std::string>& names) {
        SearchHits::Hit hit;
        const auto& values = rows.rows[row];
        hit.score = g_ascii_strtod(values[0].c_str(), nullptr);
        for (size_t i = 0; i < shown; ++i) hit.fields.emplace_back(names[i], rows.isNull(row, 1 + i) ? "" : SearchHits::clip(values[1 + i], 160));
        std::string label;
        for (size_t i = 0; i < labels; ++i) label += (i ? " · " : "") + (rows.isNull(row, 1 + shown + i) ? std::string() : values[1 + shown + i]);
        hit.key = label;
        hit.label = SearchHits::clip(label, 60);
        return hit;
    }

    // MATCH … AGAINST on a FULLTEXT index, most relevant first, in natural language mode, or boolean mode when the search
    // uses its operators (README, MySQL search). The search text is escaped as a string literal.
    SearchHits::Search searchFullText(const MySqlSearch::FullText& target, const std::vector<std::string>& key, const std::string& input, int limit, GCancellable* cancel) const {
        const auto first = input.find_first_not_of(" \t\r\n"), last = input.find_last_not_of(" \t\r\n");
        const auto query = first == std::string::npos ? "" : input.substr(first, last - first + 1);
        if (query.empty()) throw std::invalid_argument("Enter words to search for.");
        Connection connection(*this, cancel);
        std::string columns;
        for (const auto& c : target.columns) columns += (columns.empty() ? "" : ", ") + identifier(c);
        const auto match = "MATCH(" + columns + ") AGAINST (" + connection.literal(query) + " " + MySqlSearch::mode(query) + ")";
        const auto labels = key.empty() ? std::vector<std::string>{target.columns.front()} : key;
        std::vector<std::string> shown;
        for (const auto& c : target.columns) if (shown.size() < 6 && std::ranges::find(shown, c) == shown.end()) shown.push_back(c);
        for (const auto& c : key) if (shown.size() < 6 && std::ranges::find(shown, c) == shown.end()) shown.push_back(c);
        std::string select = "SELECT " + match + " AS `__score`";
        for (const auto& c : shown) select += ", " + identifier(c);
        for (const auto& c : labels) select += ", " + identifier(c);
        select += " FROM " + identifier(target.table) + " WHERE " + match + " ORDER BY `__score` DESC LIMIT " + std::to_string(std::clamp(limit, 1, 200));
        const auto started = g_get_monotonic_time();
        Result rows;
        try { rows = connection.rows(select, 200); }
        catch (const StatementError& error) {
            if (error.code == 1064 || error.code == 1191 || error.code == 1214) throw std::invalid_argument(std::string("The server couldn't run that search: ") + error.what());
            throw;
        }
        SearchHits::Search search{"Text", target.table + " (" + target.index + ")", query, "relevance", false, {}, 0};
        for (size_t i = 0; i < rows.rows.size(); ++i) search.hits.push_back(searchHit(rows, i, shown.size(), labels.size(), shown));
        search.milliseconds = SearchHits::since(started);
        return search;
    }

    // The rows nearest a vector on MariaDB, by VEC_DISTANCE_COSINE or VEC_DISTANCE_EUCLIDEAN as the column's vector index
    // uses (cosine when it has none), closest first (README, MySQL search).
    SearchHits::Search searchVector(const MySqlSearch::Reading& reading, const MySqlSearch::VectorColumn& target, const std::string& input, int limit, GCancellable* cancel) const {
        if (!reading.vectorNote.empty()) throw std::invalid_argument(reading.vectorNote);
        const auto values = SearchHits::parseVector(input);
        if (target.dimensions > 0 && static_cast<int>(values.size()) != target.dimensions)
            throw std::invalid_argument(target.column + " holds vectors of " + std::to_string(target.dimensions) + " numbers; this one has " + std::to_string(values.size()) + ".");
        const auto distance = target.index.empty() ? std::string("cosine") : target.distance;
        const auto key = reading.keys.contains(target.table) ? reading.keys.at(target.table) : std::vector<std::string>{};
        Connection connection(*this, cancel);
        std::vector<std::string> others;
        for (const auto& row : connection.rows("SELECT COLUMN_NAME FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = " +
                connection.literal(target.table) + " AND DATA_TYPE NOT IN ('vector', 'blob', 'longblob', 'mediumblob') ORDER BY ORDINAL_POSITION LIMIT 8", 8).rows)
            others.push_back(row[0]);
        const auto labels = !key.empty() ? key : others.empty() ? std::vector<std::string>{} : std::vector<std::string>{others.front()};
        const std::vector<std::string> shown(others.begin(), others.begin() + static_cast<long>(std::min<size_t>(6, others.size())));
        std::string select = "SELECT " + MySqlSearch::distanceFunction(distance) + "(" + identifier(target.column) + ", VEC_FromText(" +
            connection.literal(SearchHits::vectorText(values)) + ")) AS `__distance`";
        for (const auto& c : shown) select += ", " + identifier(c);
        for (const auto& c : labels) select += ", " + identifier(c);
        select += " FROM " + identifier(target.table) + " WHERE " + identifier(target.column) + " IS NOT NULL ORDER BY `__distance` LIMIT " + std::to_string(std::clamp(limit, 1, 200));
        const auto started = g_get_monotonic_time();
        const auto rows = connection.rows(select, 200);
        const auto first = input.find_first_not_of(" \t\r\n"), last = input.find_last_not_of(" \t\r\n");
        SearchHits::Search search{"Vector", target.table + "." + target.column, first == std::string::npos ? "" : input.substr(first, last - first + 1),
            distance + " distance", true, {}, 0};
        for (size_t i = 0; i < rows.rows.size(); ++i) search.hits.push_back(searchHit(rows, i, shown.size(), labels.size(), shown));
        search.milliseconds = SearchHits::since(started);
        return search;
    }

    // Version, uptime, connections, query rate and InnoDB buffer pool hit rate, and the connections running something
    // now. Without the PROCESS privilege the list holds only this account's connections.
    ServerOverview serverStatus(GCancellable* cancel) const {
        Connection connection(*this, cancel);
        std::map<std::string, std::string> status;
        for (const auto& row : connection.rows(R"SQL(
            SHOW GLOBAL STATUS WHERE Variable_name IN ('Uptime','Threads_connected','Threads_running','Questions',
              'Slow_queries','Innodb_buffer_pool_read_requests','Innodb_buffer_pool_reads','Aborted_connects')
        )SQL", 20).rows) {
            if (row.size() < 2) continue;
            std::string key = row[0];
            for (auto& c : key) c = static_cast<char>(g_ascii_tolower(c));
            status[key] = row[1];
        }
        const auto server = connection.rows("SELECT VERSION(), @@version_comment, @@max_connections", 1);
        const auto get = [&](std::string key) {
            for (auto& c : key) c = static_cast<char>(g_ascii_tolower(c));
            return status.contains(key) ? status[key] : std::string{};
        };
        const auto first = server.rows.empty() ? std::vector<std::string>{} : server.rows.front();
        std::string version = first.empty() ? "" : first[0];
        if (first.size() > 1 && !first[1].empty()) version += " · " + first[1];
        const auto uptime = ServerFacts::number(get("Uptime")), questions = ServerFacts::number(get("Questions"));
        const auto requests = ServerFacts::number(get("Innodb_buffer_pool_read_requests"));
        const auto reads = ServerFacts::number(get("Innodb_buffer_pool_reads"));
        std::string rate;
        if (uptime && questions && *uptime > 0) {
            std::unique_ptr<char, decltype(&g_free)> text(g_strdup_printf("%.1f", *questions / *uptime), g_free);
            rate = text.get();
        }
        ServerOverview overview;
        overview.facts = ServerFacts::kept({
            {"Version", version}, {"Up for", ServerFacts::uptime(uptime)},
            {"Connections", get("Threads_connected").empty() ? "" : get("Threads_connected") + " of " + (first.size() > 2 ? first[2] : "?") + " allowed"},
            {"Running now", get("Threads_running")}, {"Queries per second", rate}, {"Slow queries", get("Slow_queries")},
            {"Buffer pool hit rate", requests && reads ? ServerFacts::hitRate(*requests - *reads, *reads) : ""},
            {"Failed connection attempts", get("Aborted_connects")}});
        // The same connections the Activity view reads (README, MySQL and MariaDB extras), running ones only.
        const auto [source, note, connections] = readConnections(connection);
        overview.activity = MySqlExtras::runningTable(connections);
        overview.note = "Connections running something now, longest first. Sleeping connections and server threads are hidden; Activity lists every connection. " + note;
        return overview;
    }

    // ---- Extras (README, MySQL and MariaDB extras): histograms, time travel, replication, schema objects and activity.
    // Every read runs in the read-only transaction; a part the account or server can't provide is noted with what it
    // needs, and the rest is still read.

    static bool denied(const StatementError& error) { return error.code == 1044 || error.code == 1142 || error.code == 1143 || error.code == 1227; }

    static std::pair<std::string, bool> serverVersion(const Connection& connection) {
        const auto version = connection.rows("SELECT VERSION()", 1).rows.at(0).at(0);
        return {version, version.find("MariaDB") != std::string::npos};
    }

    // Column histograms: MySQL 8.0+ from information_schema.COLUMN_STATISTICS, MariaDB from mysql.column_stats, which
    // needs SELECT on it. Columns without one are listed with the statement that would build it.
    MySqlExtras::HistogramReading histograms(const std::string& chosen, GCancellable* cancel) const {
        Connection connection(*this, cancel);
        MySqlExtras::HistogramReading reading;
        reading.chosen = chosen;
        std::tie(reading.version, reading.mariaDb) = serverVersion(connection);
        try {
            if (reading.mariaDb) {
                const auto share = ServerFacts::number(connection.rows("SELECT @@analyze_sample_percentage", 1).rows.at(0).at(0));
                const std::string sampling = !share ? "" : *share == 0 ? "Chosen by the server (analyze_sample_percentage = 0)"
                    : MySqlExtras::percent(*share / 100) + " of rows (analyze_sample_percentage)";
                const auto result = connection.rows(MySqlExtras::mariaDbHistogramQuery, 1000, 4'000'000);
                for (const auto& row : result.rows) {
                    try {
                        reading.histograms.push_back(MySqlExtras::parseMariaDb(row[0], row[1], row[2], row[3], row[4], row[5],
                            ServerFacts::number(row[6]).value_or(0), sampling));
                    } catch (const std::invalid_argument&) {}
                }
            } else if (MySqlExtras::versionNumber(reading.version).first < 8) {
                reading.note = "Histograms need MySQL 8.0 or later; this server is MySQL " + reading.version + ".";
            } else {
                for (const auto& row : connection.rows(MySqlExtras::mySqlHistogramQuery, 1000, 4'000'000).rows) {
                    try { reading.histograms.push_back(MySqlExtras::parseMySql(row[0], row[1], row[2])); }
                    catch (const std::invalid_argument&) {}
                }
            }
        } catch (const StatementError& error) {
            if (denied(error))
                reading.note = reading.mariaDb ? "Reading MariaDB's histograms needs SELECT on mysql.column_stats, which this account doesn't have."
                    : std::string("This account can't read information_schema.COLUMN_STATISTICS: ") + error.what();
            else if (error.code == 1109 || error.code == 1146)
                reading.note = "This server keeps no column histograms; they need MySQL 8.0 or MariaDB 10.0 or later.";
            else throw;
        }
        std::set<std::pair<std::string, std::string>> have;
        for (const auto& h : reading.histograms) have.insert({h.table, h.column});
        for (const auto& row : connection.rows(MySqlExtras::histogramColumnQuery, 2000).rows) {
            std::string type = row[2];
            for (auto& ch : type) ch = static_cast<char>(g_ascii_tolower(ch));
            if (!have.contains({row[0], row[1]}) && MySqlExtras::histogrammable(reading.mariaDb, type)) reading.without.push_back({row[0], row[1], row[2]});
        }
        for (const auto& row : connection.rows(MySqlExtras::tableRowsQuery, 10'000).rows)
            reading.tableRows[row[0]] = static_cast<long long>(ServerFacts::number(row[1]).value_or(0));
        return reading;
    }

    // A system-versioned table as it was at a moment: FOR SYSTEM_TIME AS OF, at a slider position between the earliest
    // row_start and now, or at one of the recorded changes (moment, when it is set).
    MySqlExtras::TimeTravelReading timeTravel(const std::string& table, double fraction, const std::string& moment, GCancellable* cancel) const {
        Connection connection(*this, cancel);
        MySqlExtras::TimeTravelReading reading;
        std::tie(reading.version, reading.mariaDb) = serverVersion(connection);
        if (!reading.mariaDb) {
            reading.note = "Time travel reads system-versioned tables (WITH SYSTEM VERSIONING), which MariaDB has and MySQL doesn't.";
            return reading;
        }
        for (const auto& row : connection.rows("SELECT TABLE_NAME FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() "
            "AND TABLE_TYPE = 'SYSTEM VERSIONED' ORDER BY TABLE_NAME", 500).rows) reading.tables.push_back(row[0]);
        if (reading.tables.empty()) {
            reading.note = "This database has no system-versioned tables. A table keeps its history once it has ADD SYSTEM VERSIONING; DB Cowboy is read-only, so it doesn't add it.";
            return reading;
        }
        reading.table = std::ranges::find(reading.tables, table) != reading.tables.end() ? table : reading.tables.front();
        const auto name = identifier(database) + "." + identifier(reading.table);
        const auto predicate = " WHERE CAST(TABLE_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY) AND CAST(TABLE_NAME AS BINARY) = CAST(" +
            connection.literal(reading.table) + " AS BINARY)";
        std::tie(reading.start, reading.end) = systemPeriod(connection, name, predicate);
        const auto type = connection.rows("SELECT DATA_TYPE FROM information_schema.COLUMNS" + predicate + " AND COLUMN_NAME = " + connection.literal(reading.start), 1);
        std::string startType = type.rows.empty() ? "" : type.rows[0][0];
        for (auto& ch : startType) ch = static_cast<char>(g_ascii_tolower(ch));
        if (MySqlExtras::contains(startType, "int")) {
            reading.note = reading.table + " records its history by transaction id, not by time, so it has no moments to travel between.";
            return reading;
        }
        const auto start = identifier(reading.start), end = identifier(reading.end);
        const std::string format = std::string("'") + MySqlExtras::momentFormat + "'";
        const auto range = connection.rows("SELECT DATE_FORMAT(MIN(" + start + "), " + format + "), DATE_FORMAT(NOW(6), " + format +
            "), TIMESTAMPDIFF(MICROSECOND, MIN(" + start + "), NOW(6)) FROM " + name + " FOR SYSTEM_TIME ALL", 1);
        if (range.rows.empty() || range.isNull(0, 0)) {
            reading.note = reading.table + " has no rows and no history yet.";
            return reading;
        }
        reading.earliest = range.rows[0][0];
        reading.now = range.rows[0][1];
        reading.span = std::stoll(range.rows[0][2]);
        const auto earliest = connection.literal(reading.earliest);
        for (const auto& row : connection.rows("SELECT DATE_FORMAT(m, " + format + "), TIMESTAMPDIFF(MICROSECOND, " + earliest + ", m) FROM (SELECT " + start +
            " AS m FROM " + name + " FOR SYSTEM_TIME ALL UNION SELECT " + end + " FROM " + name + " FOR SYSTEM_TIME ALL) AS changes WHERE m <= NOW(6) ORDER BY m", 1000).rows)
            reading.changes.push_back({row[0], std::stoll(row[1])});
        if (!moment.empty() && MySqlExtras::isMoment(moment)) {
            const auto at = connection.rows("SELECT DATE_FORMAT(" + connection.literal(moment) + ", " + format + "), TIMESTAMPDIFF(MICROSECOND, " + earliest + ", " +
                connection.literal(moment) + ")", 1);
            reading.moment = at.rows.at(0).at(0);
            reading.fraction = reading.span > 0 ? std::clamp(static_cast<double>(std::stoll(at.rows[0][1])) / static_cast<double>(reading.span), 0.0, 1.0) : 1;
        } else {
            const auto offset = MySqlExtras::offset(fraction, reading.span);
            reading.moment = connection.rows("SELECT DATE_FORMAT(TIMESTAMPADD(MICROSECOND, " + std::to_string(offset) + ", " + earliest + "), " + format + ")", 1).rows.at(0).at(0);
            reading.fraction = reading.span > 0 ? static_cast<double>(offset) / static_cast<double>(reading.span) : 1;
        }
        if (!MySqlExtras::isMoment(reading.moment)) throw std::runtime_error("MariaDB returned an unexpected moment.");
        const auto asOf = name + " FOR SYSTEM_TIME AS OF TIMESTAMP " + connection.literal(reading.moment);
        reading.count = std::stoll(connection.rows("SELECT COUNT(*) FROM " + asOf, 1).rows.at(0).at(0));
        reading.currentCount = std::stoll(connection.rows("SELECT COUNT(*) FROM " + name, 1).rows.at(0).at(0));
        std::string order;
        for (const auto& key : connection.rows("SELECT COLUMN_NAME FROM information_schema.STATISTICS" + predicate + " AND INDEX_NAME = 'PRIMARY' ORDER BY SEQ_IN_INDEX", 64).rows)
            if (g_ascii_strcasecmp(key[0].c_str(), reading.end.c_str()) != 0) order += (order.empty() ? " ORDER BY " : ", ") + identifier(key[0]);
        reading.rows = connection.rows("SELECT * FROM " + asOf + order + " LIMIT 201", 200);
        return reading;
    }

    // Replication: the channels this server replicates from, the replicas reading from it, its binary log position and,
    // on a Galera node, its wsrep status. Each part says which privilege it needs when the account lacks it.
    MySqlExtras::ReplicationReading replication(GCancellable* cancel) const {
        Connection connection(*this, cancel);
        MySqlExtras::ReplicationReading reading;
        std::tie(reading.version, reading.mariaDb) = serverVersion(connection);
        const auto [major, minor] = MySqlExtras::versionNumber(reading.version);
        int patch = 0;
        if (std::smatch match; std::regex_search(reading.version, match, std::regex(R"(^\d+\.\d+\.(\d+))"))) patch = std::stoi(match[1].str());
        const bool replicaWords = !reading.mariaDb && (major > 8 || (major == 8 && minor >= 1) || (major == 8 && minor == 0 && patch >= 22));
        for (const auto& row : connection.rows("SHOW GLOBAL VARIABLES WHERE Variable_name IN ('server_id','log_bin','read_only','super_read_only','binlog_format',"
            "'gtid_mode','gtid_executed','gtid_binlog_pos','gtid_current_pos','gtid_slave_pos','wsrep_on')", 50, 1'000'000).rows)
            reading.variables[row[0]] = row[1];
        if (reading.variables.contains("wsrep_on")) reading.wsrep["wsrep_on"] = reading.variables["wsrep_on"];
        try {
            reading.channels = MySqlExtras::channels(connection.rows(reading.mariaDb ? "SHOW ALL SLAVES STATUS" : replicaWords ? "SHOW REPLICA STATUS" : "SHOW SLAVE STATUS", 100, 1'000'000));
        } catch (const StatementError& error) {
            if (!denied(error)) throw;
            reading.channelNote = reading.mariaDb
                ? "Reading replication channels needs the SLAVE MONITOR privilege (also called REPLICA MONITOR), which this account doesn't have."
                : "Reading replication channels needs the REPLICATION CLIENT privilege, which this account doesn't have.";
        }
        try { reading.replicas = connection.rows(replicaWords ? "SHOW REPLICAS" : "SHOW SLAVE HOSTS", 200); }
        catch (const StatementError& error) {
            if (!denied(error)) throw;
            reading.replicaNote = reading.mariaDb
                ? "Listing connected replicas needs the REPLICATION MASTER ADMIN privilege, which this account doesn't have."
                : "Listing connected replicas needs the REPLICATION SLAVE privilege, which this account doesn't have.";
        }
        if (reading.get("log_bin") == "1" || reading.get("log_bin") == "ON") {
            try {
                const auto sql = reading.mariaDb ? "SHOW BINLOG STATUS" : major > 8 || (major == 8 && minor >= 2) ? "SHOW BINARY LOG STATUS" : "SHOW MASTER STATUS";
                try { reading.binaryLog = connection.rows(sql, 10, 1'000'000); }
                catch (const StatementError& error) {
                    // MariaDB before 10.5.2 knows only SHOW MASTER STATUS.
                    if (error.code != 1064) throw;
                    reading.binaryLog = connection.rows("SHOW MASTER STATUS", 10, 1'000'000);
                }
            } catch (const StatementError& error) {
                if (!denied(error)) throw;
                reading.binaryLogNote = reading.mariaDb
                    ? "Reading the binary log position needs the BINLOG MONITOR privilege, which this account doesn't have."
                    : "Reading the binary log position needs the REPLICATION CLIENT privilege, which this account doesn't have.";
            }
        } else reading.binaryLogNote = "This server doesn't write a binary log (log_bin is off), so no replica can read from it.";
        if (reading.galera())
            for (const auto& row : connection.rows("SHOW GLOBAL STATUS LIKE 'wsrep\\_%'", 500).rows) reading.wsrep[row[0]] = row[1];
        return reading;
    }

    // Routines with parameters and bodies, triggers, events with their schedule, MariaDB sequences, invisible indexes,
    // generated columns and JSON columns in this database, each with its definition.
    MySqlExtras::ObjectReading objects(GCancellable* cancel) const {
        Connection connection(*this, cancel);
        MySqlExtras::ObjectReading reading;
        std::tie(reading.version, reading.mariaDb) = serverVersion(connection);
        auto part = [&](const std::function<void()>& read) -> std::string {
            try { read(); return ""; }
            catch (const StatementError& error) { return denied(error) ? std::string("This account can't read it: ") + error.what() : std::string(error.what()); }
        };
        reading.routineNote = part([&] {
            for (const auto& row : connection.rows(MySqlExtras::parameterQuery, 5000).rows)
                reading.parameters.push_back({row[0], std::stoi(row[1]), row[2], row[3], row[4]});
            auto table = Figures::table({"Name", "Kind", "Signature", "Deterministic", "Data access", "Security", "Definer", "Created", "Last altered", "Definition", "Comment"});
            for (const auto& row : connection.rows(MySqlExtras::routineQuery, 1000, 1'000'000).rows) {
                std::vector<MySqlExtras::Parameter> own;
                for (const auto& p : reading.parameters) if (p.routine == row[0]) own.push_back(p);
                const auto signature = MySqlExtras::signature(row[0], row[1], row[2], own);
                Figures::addRow(table, {row[0], row[1], signature, row[4] == "YES" ? "Yes" : "No", row[5], row[6], row[7], row[8], row[9],
                    row[3].empty() ? "Hidden: this account can't read the body" : "CREATE " + signature + "\n" + row[3], row[10]});
            }
            reading.routines = std::move(table);
        });
        reading.triggerNote = part([&] {
            auto table = Figures::table({"Name", "Table", "Fires", "Order", "Definer", "Created", "Definition"});
            for (const auto& row : connection.rows(MySqlExtras::triggerQuery, 1000, 1'000'000).rows)
                Figures::addRow(table, {row[0], row[1], row[2] + " " + row[3], row[4], row[6], row[7],
                    "CREATE TRIGGER " + MySqlExtras::ident(row[0]) + " " + row[2] + " " + row[3] + " ON " + MySqlExtras::ident(row[1]) + " FOR EACH ROW\n" + row[5]});
            reading.triggers = std::move(table);
        });
        reading.eventNote = part([&] {
            reading.scheduler = connection.rows("SELECT @@event_scheduler", 1).rows.at(0).at(0);
            auto table = Figures::table({"Name", "Schedule", "Status", "On completion", "Last run", "Definer", "Time zone", "Definition"});
            for (const auto& row : connection.rows(MySqlExtras::eventQuery, 1000, 1'000'000).rows) {
                const auto schedule = MySqlExtras::schedule(row[1], row[2], row[3], row[4], row[5], row[6]);
                const auto status = row[7] == "ENABLED" ? "ENABLE" : row[7] == "DISABLED" ? "DISABLE" : row[7];
                Figures::addRow(table, {row[0], schedule, row[7], row[8], row[9].empty() ? "Never" : row[9], row[11], row[12],
                    "CREATE EVENT " + MySqlExtras::ident(row[0]) + " ON SCHEDULE " + schedule + " " + status + "\nDO " + row[10]});
            }
            reading.events = std::move(table);
        });
        if (reading.mariaDb)
            reading.sequenceNote = part([&] {
                auto table = Figures::table({"Name", "Next value not cached", "Minimum", "Maximum", "Increment", "Cache", "Cycles", "Definition"});
                for (const auto& row : connection.rows(MySqlExtras::sequenceListQuery, 200).rows) {
                    const auto name = identifier(database) + "." + identifier(row[0]);
                    const auto create = connection.rows("SHOW CREATE SEQUENCE " + name, 1, 1'000'000);
                    const auto state = connection.rows("SELECT next_not_cached_value, minimum_value, maximum_value, increment, cache_size, cycle_option FROM " + name, 1);
                    const auto s = state.rows.empty() ? std::vector<std::string>(6) : state.rows[0];
                    Figures::addRow(table, {row[0], s[0], s[1], s[2], s[3], s[4], s[5] == "1" ? "Yes" : "No", create.rows.empty() ? "" : create.rows[0][1]});
                }
                reading.sequences = std::move(table);
            });
        reading.invisibleNote = part([&] {
            auto table = connection.rows(reading.mariaDb ? MySqlExtras::mariaDbInvisibleQuery : MySqlExtras::mySqlInvisibleQuery, 1000);
            table.columns.push_back("To use it again");
            for (size_t i = 0; i < table.rows.size(); ++i) {
                auto& row = table.rows[i];
                row[3] = row[3] == "1" ? "Yes" : "No";
                row.push_back("ALTER TABLE " + MySqlExtras::ident(row[0]) + " ALTER INDEX " + MySqlExtras::ident(row[1]) + (reading.mariaDb ? " NOT IGNORED;" : " VISIBLE;"));
                table.nullColumns[i].push_back(false);
            }
            reading.invisible = std::move(table);
        });
        if (reading.mariaDb && reading.invisibleNote.find("IGNORED") != std::string::npos) reading.invisibleNote = "Ignored indexes need MariaDB 10.6 or later.";
        reading.generatedNote = part([&] { reading.generated = connection.rows(MySqlExtras::generatedQuery, 2000); });
        reading.jsonNote = part([&] { reading.json = connection.rows(reading.mariaDb ? MySqlExtras::mariaDbJsonQuery : MySqlExtras::mySqlJsonQuery, 2000); });
        return reading;
    }

    // What each connection is running, for how long and in what state: from performance_schema.threads when the account
    // may read it, which lists every connection, else from information_schema.PROCESSLIST, which without the PROCESS
    // privilege lists only this account's.
    MySqlExtras::ActivityReading activity(bool hideSleeping, GCancellable* cancel) const {
        Connection connection(*this, cancel);
        MySqlExtras::ActivityReading reading;
        reading.hideSleeping = hideSleeping;
        reading.version = serverVersion(connection).first;
        reading.self = std::stoll(connection.rows("SELECT CONNECTION_ID()", 1).rows.at(0).at(0));
        std::tie(reading.source, reading.note, reading.connections) = readConnections(connection);
        return reading;
    }

    // Every connection, for Activity and the Server view: where it was read from, a note on what that covers, and the list.
    static std::tuple<std::string, std::string, std::vector<MySqlExtras::Connection>> readConnections(const Connection& connection) {
        std::string why, source, note;
        std::optional<Result> rows;
        const auto enabled = connection.rows("SELECT @@performance_schema", 1).rows.at(0).at(0);
        if (enabled == "1" || enabled == "ON") {
            try {
                rows = connection.rows(MySqlExtras::threadQuery, 1000);
                source = "performance_schema.threads";
                note = "Every client connection and server thread, from performance_schema.threads.";
            } catch (const StatementError& error) {
                if (!denied(error)) throw;
                why = "Reading performance_schema.threads needs SELECT on it, so this list comes from information_schema.PROCESSLIST.";
            }
        } else why = "performance_schema is off, so this list comes from information_schema.PROCESSLIST.";
        if (!rows) {
            rows = connection.rows(MySqlExtras::processListQuery, 1000);
            source = "information_schema.PROCESSLIST";
            note = why + " Without the PROCESS privilege it lists only this account's connections.";
        }
        std::vector<MySqlExtras::Connection> connections;
        for (const auto& row : rows->rows)
            connections.push_back({std::stoll(row[0]), row[1], row[2], row[3], row[4],
                static_cast<long long>(ServerFacts::number(row[5]).value_or(0)), row[6], row[7], row[8]});
        return {source, note, connections};
    }

    // ---- Reviewed row edits (README, MySQL and MariaDB row edits). Browsing stays in the read-only transaction; only
    // apply() opens a write connection, and only for one batch.

    // A column in the form its original value is captured and compared in: the server's text form, or hex for binary
    // columns, so floats, dates, JSON and bytes compare equal to what was read.
    static std::string exactForm(const EngineChanges::Column& column, const std::string& prefix = "") {
        const auto name = prefix + identifier(column.name);
        return column.binary ? "HEX(" + name + ")" : "CAST(" + name + " AS CHAR)";
    }

    static bool binaryType(std::string type) {
        for (auto& ch : type) ch = static_cast<char>(g_ascii_tolower(ch));
        static const std::set<std::string> binary{"binary", "varbinary", "tinyblob", "blob", "mediumblob", "longblob", "bit",
            "geometry", "point", "linestring", "polygon", "multipoint", "multilinestring", "multipolygon", "geometrycollection", "geomcollection"};
        return binary.contains(type);
    }

    // What can be staged on a table, and why not: base tables in a transactional engine; updates and deletes need the
    // PRIMARY KEY, or a UNIQUE key on NOT NULL columns when there is none.
    EngineChanges::Table describe(const Connection& connection, const std::string& name) const {
        EngineChanges::Table table;
        table.name = name;
        const auto where = " WHERE TABLE_SCHEMA = " + connection.literal(database) + " AND TABLE_NAME = " + connection.literal(name);
        const auto kind = connection.rows("SELECT TABLE_TYPE, COALESCE(ENGINE, ''), COALESCE(CREATE_OPTIONS, ''), COALESCE(ROW_FORMAT, '') "
            "FROM information_schema.TABLES" + where, 1);
        if (kind.rows.empty()) throw std::runtime_error(name + " is no longer in " + database + ". Refresh the schema.");
        const auto& type = kind.rows[0][0];
        auto engine = kind.rows[0][1], options = kind.rows[0][2], format = kind.rows[0][3];
        std::string upper = engine, lowerOptions = options;
        for (auto& ch : upper) ch = static_cast<char>(g_ascii_toupper(ch));
        for (auto& ch : lowerOptions) ch = static_cast<char>(g_ascii_tolower(ch));
        if (type == "VIEW" || type == "SYSTEM VIEW") table.readOnly = EngineChanges::viewReason();
        else if (type != "BASE TABLE" && type != "SYSTEM VERSIONED")
            table.readOnly = "Only base tables can be edited here; " + name + " is a " + type + ".";
        else if (!(upper == "INNODB" || upper == "ROCKSDB" ||
                   (upper == "ARIA" && lowerOptions.find("transactional=0") == std::string::npos && (format.empty() || format == "Page"))))
            table.readOnly = EngineChanges::engineReason(engine.empty() ? "unknown" : engine);
        const auto columns = connection.rows("SELECT COLUMN_NAME, COLUMN_TYPE, DATA_TYPE, IS_NULLABLE, COLUMN_DEFAULT IS NOT NULL, EXTRA "
            "FROM information_schema.COLUMNS" + where + " ORDER BY ORDINAL_POSITION", 4096);
        for (const auto& row : columns.rows) {
            std::string extra = row[5];
            for (auto& ch : extra) ch = static_cast<char>(g_ascii_tolower(ch));
            EngineChanges::Column column;
            column.name = row[0];
            column.type = row[1];
            column.binary = binaryType(row[2]);
            column.nullable = row[3] == "YES";
            column.autoIncrement = extra.find("auto_increment") != std::string::npos;
            column.generated = extra.find("virtual generated") != std::string::npos || extra.find("stored generated") != std::string::npos ||
                extra.find("persistent generated") != std::string::npos || extra.find("row start") != std::string::npos ||
                extra.find("row end") != std::string::npos;
            column.hasDefault = row[4] == "1" || column.nullable || column.autoIncrement;
            table.columns.push_back(std::move(column));
        }
        if (table.columns.empty()) throw std::runtime_error("This account can't see the columns of " + name + ".");
        const auto indexes = connection.rows("SELECT INDEX_NAME, COALESCE(COLUMN_NAME, ''), NON_UNIQUE, SUB_PART IS NOT NULL "
            "FROM information_schema.STATISTICS" + where + " ORDER BY INDEX_NAME <> 'PRIMARY', INDEX_NAME, SEQ_IN_INDEX", 4096);
        std::vector<std::pair<std::string, std::vector<std::string>>> candidates;
        std::set<std::string> unusable;
        for (const auto& row : indexes.rows) {
            const auto column = table.column(row[1]);
            if (row[2] != "0" || row[3] != "0" || !column || column->nullable) unusable.insert(row[0]);
            if (candidates.empty() || candidates.back().first != row[0]) candidates.push_back({row[0], {}});
            candidates.back().second.push_back(row[1]);
        }
        for (const auto& [index, names] : candidates) {
            if (unusable.contains(index)) continue;
            table.key = names;
            std::string list;
            for (const auto& key : names) list += (list.empty() ? "" : ", ") + key;
            table.keyDescription = index == "PRIMARY" ? "PRIMARY KEY (" + list + ")" : "UNIQUE NOT NULL key " + index + " (" + list + ")";
            break;
        }
        for (auto& column : table.columns) column.key = std::ranges::find(table.key, column.name) != table.key.end();
        if (table.key.empty()) table.noKey = "Updates and deletes need a PRIMARY KEY or a UNIQUE key on NOT NULL columns; this table has neither, so only inserts can be staged.";
        return table;
    }

    EngineChanges::Table describe(const std::string& name, GCancellable* cancel) const {
        Connection connection(*this, cancel);
        return describe(connection, name);
    }

    // Re-reads one row by its key in the exact form, for the change staged on it (the original the apply compares with).
    EngineChanges::Change capture(const std::string& name, EngineChanges::Kind kind, const std::vector<EngineChanges::Cell>& key,
                                  GCancellable* cancel) const {
        Connection connection(*this, cancel);
        const auto table = describe(connection, name);
        if (!table.keyed()) throw std::runtime_error(table.readOnly.empty() ? table.noKey : table.readOnly);
        if (key.size() != table.key.size()) throw std::runtime_error("The table's key changed since the rows were read. Refresh the table.");
        std::string select, where;
        for (const auto& column : table.columns) select += (select.empty() ? "" : ", ") + exactForm(column);
        for (size_t i = 0; i < key.size(); ++i) {
            const auto& column = *table.column(table.key[i]);
            if (key[i].type == EngineChanges::Cell::Type::null) throw std::runtime_error("The row's key is NULL, so the row can't be found again.");
            where += (where.empty() ? "" : " AND ") + identifier(column.name) + " = " +
                (column.binary ? "UNHEX(" + connection.literal(key[i].bytes) + ")" : connection.literal(key[i].bytes));
        }
        const auto rows = connection.exact("SELECT " + select + " FROM " + identifier(database) + "." + identifier(name) + " WHERE " + where + " LIMIT 2", 2);
        if (rows.size() != 1) throw std::runtime_error("That row is no longer in " + name + ". Refresh the table.");
        EngineChanges::Change change;
        change.kind = kind;
        change.table = name;
        for (size_t i = 0; i < key.size(); ++i) change.key.emplace_back(table.key[i], key[i]);
        for (size_t i = 0; i < table.columns.size(); ++i)
            change.original.emplace_back(table.columns[i].name, rows[0][i] ? EngineChanges::Cell::text(*rows[0][i]) : EngineChanges::Cell::null());
        return change;
    }

    struct Prepared { std::string sql; std::vector<std::optional<std::string>> parameters; };

    // The statement a staged change runs: a key match plus every other column equal to its original, null-safely and in
    // the exact form; inserts and assignments bind the typed text and let the server cast it.
    Prepared prepare(const EngineChanges::Table& table, const EngineChanges::Change& change) const {
        using EngineChanges::Kind;
        if (!table.readOnly.empty()) throw std::runtime_error(table.readOnly);
        const auto target = identifier(database) + "." + identifier(table.name);
        Prepared prepared;
        std::string assignments, names, placeholders;
        for (const auto& value : change.values) {
            const auto column = table.column(value.column);
            if (!column) throw std::runtime_error(value.column + " is no longer a column of " + table.name + ". Discard the change and stage it again.");
            if (column->generated) throw std::runtime_error(value.column + " is a generated column and can't be assigned.");
            if (change.kind == Kind::update && column->key) throw std::runtime_error(value.column + " is part of the key and isn't edited here.");
            if (!value.value && !column->nullable) throw std::runtime_error(value.column + " is required and can't be NULL.");
            auto bound = value.value;
            if (column->binary && bound) {
                auto trimmed = *bound;
                if (trimmed.starts_with("0x") || trimmed.starts_with("0X")) trimmed.erase(0, 2);
                if (!EngineChanges::Cell::unhex(trimmed)) throw std::runtime_error("Enter " + value.column + " as hex digits, such as 00FF10.");
                bound = trimmed;
            }
            const auto slot = column->binary ? std::string("UNHEX(?)") : std::string("?");
            if (change.kind == Kind::insert) {
                names += (names.empty() ? "" : ", ") + identifier(value.column);
                placeholders += (placeholders.empty() ? "" : ", ") + slot;
            } else assignments += (assignments.empty() ? "" : ", ") + identifier(value.column) + " = " + slot;
            prepared.parameters.push_back(std::move(bound));
        }
        if (change.kind == Kind::insert) {
            prepared.sql = "INSERT INTO " + target + " (" + names + ") VALUES (" + placeholders + ")";
            return prepared;
        }
        if (!table.keyed()) throw std::runtime_error(table.noKey);
        if (change.kind == Kind::update && change.values.empty()) throw std::runtime_error("There are no changed column values to stage.");
        if (change.key.size() != table.key.size() || change.original.size() != table.columns.size())
            throw std::runtime_error(table.name + " changed since the row was staged. Discard the change and stage it again.");
        std::string where;
        for (size_t i = 0; i < table.key.size(); ++i) {
            const auto& column = *table.column(table.key[i]);
            if (change.key[i].first != column.name) throw std::runtime_error(table.name + "'s key changed since the row was staged. Discard the change and stage it again.");
            where += (where.empty() ? "" : " AND ") + identifier(column.name) + (column.binary ? " = UNHEX(?)" : " = ?");
            prepared.parameters.push_back(change.key[i].second.bytes);
        }
        for (const auto& column : table.columns) {
            if (column.key) continue;
            const auto original = change.originalValue(column.name);
            if (!original) throw std::runtime_error(table.name + " changed since the row was staged. Discard the change and stage it again.");
            where += " AND " + exactForm(column) + " <=> ?";
            prepared.parameters.push_back(original->type == EngineChanges::Cell::Type::null ? std::nullopt : std::optional(original->bytes));
        }
        prepared.sql = change.kind == Kind::update ? "UPDATE " + target + " SET " + assignments + " WHERE " + where
                                                   : "DELETE FROM " + target + " WHERE " + where;
        return prepared;
    }

    // The statements as the review shows them, with each parameter's value.
    std::vector<EngineChanges::Statement> statements(const EngineChanges::Table& table, const EngineChanges::Change& change) const {
        const auto prepared = prepare(table, change);
        EngineChanges::Statement statement{prepared.sql, {}};
        for (const auto& parameter : prepared.parameters)
            statement.parameters.push_back(parameter ? EngineChanges::Cell::text(*parameter).parameter() : "NULL");
        return {statement};
    }

    // Applies a reviewed batch on a separate write connection, in one transaction: each statement must match exactly one
    // row, or the whole batch is rolled back.
    void apply(const std::vector<EngineChanges::Change>& batch, GCancellable* cancel) const {
        if (batch.empty()) return;
        if (batch.size() > EngineChanges::batchLimit) throw std::runtime_error("A batch holds at most 1,000 changes.");
        Connection connection(*this, cancel, true);
        std::map<std::string, EngineChanges::Table> tables;
        try {
            for (const auto& change : batch) {
                auto known = tables.find(change.table);
                if (known == tables.end()) known = tables.emplace(change.table, describe(connection, change.table)).first;
                const auto prepared = prepare(known->second, change);
                long long matched = 0;
                try { matched = connection.run(prepared.sql, prepared.parameters); }
                catch (const StatementError& error) {
                    if (denied(error) || error.code == 1370 || error.code == 1045) throw EngineChanges::denied(change.table, error.what());
                    throw std::runtime_error(std::string(EngineChanges::kindName(change.kind)) + " on " + change.table + " failed: " + error.what() +
                        " The entire batch was rolled back.");
                }
                if (matched != 1) throw EngineChanges::conflict(change, matched);
            }
            connection.execute("COMMIT");
        } catch (...) {
            connection.rollback();
            throw;
        }
    }

    Result query(const std::string& sql, bool plan, GCancellable* cancel) const {
        Connection connection(*this, cancel);
        const auto mode = connection.rows("SELECT @@SESSION.sql_mode", 1).rows.at(0).at(0);
        validate(sql, mode);
        return connection.rows(plan ? "EXPLAIN FORMAT=JSON " + sql : sql, resultLimit);
    }
};
