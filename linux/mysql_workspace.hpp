#pragma once

#include "engine_uri.hpp"
#include "server_overview.hpp"
#include "mysql_health.hpp"
#include "mysql_plugins.hpp"
#include "mysql_search.hpp"
#include "system_ca.hpp"

#include "database.hpp"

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
        Connection(const MySqlWorkspace& workspace, GCancellable* cancellation) : cancellation(cancellation) {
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
                workspace.database.c_str(), workspace.port, nullptr, 0))
                throw std::runtime_error("Could not connect. Check the database, credentials, TLS and permissions.");
            execute("SET SESSION TRANSACTION ISOLATION LEVEL READ COMMITTED");
            execute("START TRANSACTION READ ONLY");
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

        Result rows(const std::string& sql, size_t limit, size_t textLimit = 4000) const {
            execute(sql);
            std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)> response(mysql_use_result(handle.get()), mysql_free_result);
            if (!response) throw std::runtime_error(mysql_error(handle.get()));
            Result output;
            const auto count = mysql_num_fields(response.get());
            const auto fields = mysql_fetch_fields(response.get());
            for (unsigned int column = 0; column < count; ++column) output.columns.emplace_back(fields[column].name);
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
        for (const auto& key : keys.rows) order += (order.empty() ? " ORDER BY " : ", ") + identifier(key[0]);
        return connection.rows("SELECT * FROM " + identifier(database) + "." + identifier(relation.name) + order +
            " LIMIT 101 OFFSET " + std::to_string(static_cast<uint64_t>(page) * pageSize), pageSize);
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

    History versionHistory(const Relation& relation, GCancellable* cancel) const {
        if (!relation.hasVersionHistory()) throw std::invalid_argument("Select a MariaDB system-versioned table.");
        Connection connection(*this, cancel);
        const auto table = identifier(database) + "." + identifier(relation.name);
        const auto predicate = " WHERE CAST(TABLE_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY) AND CAST(TABLE_NAME AS BINARY) = CAST(" +
            connection.literal(relation.name) + " AS BINARY)";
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
        overview.activity = connection.rows(R"SQL(
            SELECT ID AS `Connection`, USER AS `User`, HOST AS `Host`, DB AS `Database`, COMMAND AS `Command`,
                   TIME AS `Seconds`, STATE AS `State`, LEFT(INFO, 300) AS `Statement`
            FROM information_schema.PROCESSLIST WHERE COMMAND NOT IN ('Sleep', 'Daemon', 'Binlog Dump')
            ORDER BY TIME DESC LIMIT 100
        )SQL", 100);
        overview.note = "Connections running something now, longest first. Idle connections are hidden. Without the PROCESS privilege only this account's connections are listed.";
        return overview;
    }

    Result query(const std::string& sql, bool plan, GCancellable* cancel) const {
        Connection connection(*this, cancel);
        const auto mode = connection.rows("SELECT @@SESSION.sql_mode", 1).rows.at(0).at(0);
        validate(sql, mode);
        return connection.rows(plan ? "EXPLAIN FORMAT=JSON " + sql : sql, resultLimit);
    }
};
