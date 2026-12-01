#pragma once

#include "engine_uri.hpp"

#include "database.hpp"
#include "sqlite_space.hpp"
#include "sqlite_capabilities.hpp"
#include "sqlite_search.hpp"
#include "sqlite_json.hpp"
#include "sqlite_rtree.hpp"
#include "sqlite_traits.hpp"
#include "sqlite_triggers.hpp"

#include <gio/gio.h>
#include <sqlite3.h>

#include <filesystem>
#include <set>
#include <sys/stat.h>

class SqliteWorkspace {
public:
    static constexpr int pageSize = 100;
    struct Relation { std::string name, kind, definition; };
    struct Overview {
        std::string version, journal;
        uintmax_t bytes = 0;
        std::vector<Relation> relations;
    };

private:
    using Handle = std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)>;
    using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
    std::filesystem::path path;
    std::filesystem::path openedPath;
    using FileIdentity = std::pair<dev_t, ino_t>;
    FileIdentity openedIdentity;

    static std::optional<FileIdentity> fileIdentity(const std::filesystem::path& file) {
        struct stat attributes {};
        if (::stat(file.c_str(), &attributes) != 0 || !S_ISREG(attributes.st_mode)) return std::nullopt;
        return FileIdentity{attributes.st_dev, attributes.st_ino};
    }

    void requireOriginalFile() const {
        if (fileIdentity(path) != openedIdentity)
            throw std::runtime_error("The SQLite file changed on disk. Reopen it to continue.");
    }

    struct Connection {
        Handle db{nullptr, sqlite3_close_v2};
        GCancellable* cancellation;
        gint64 deadline = g_get_monotonic_time() + 12 * G_TIME_SPAN_SECOND;

        Connection(const SqliteWorkspace& workspace, GCancellable* cancellation) : cancellation(cancellation) {
            workspace.requireOriginalFile();
            sqlite3* handle = nullptr;
            const auto status = sqlite3_open_v2(workspace.path.c_str(), &handle, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, nullptr);
            db.reset(handle);
            check(status);
            workspace.requireOriginalFile();
            sqlite3_busy_timeout(db.get(), 4'000);
            sqlite3_limit(db.get(), SQLITE_LIMIT_LENGTH, 16 * 1024 * 1024);
            check(sqlite3_exec(db.get(), "PRAGMA trusted_schema=OFF; PRAGMA query_only=ON", nullptr, nullptr, nullptr));
            sqlite3_progress_handler(db.get(), 2000, +[](void* context) -> int {
                auto scope = static_cast<Connection*>(context);
                return (scope->cancellation && g_cancellable_is_cancelled(scope->cancellation)) ||
                    g_get_monotonic_time() >= scope->deadline;
            }, this);
        }

        void check(int status) const {
            if (status == SQLITE_OK) return;
            if (status == SQLITE_INTERRUPT) throw std::runtime_error("SQLite read canceled or timed out.");
            throw std::runtime_error(db ? sqlite3_errmsg(db.get()) : "Could not open the SQLite file.");
        }

        Statement prepare(const std::string& sql, const char** tail = nullptr) const {
            sqlite3_stmt* value = nullptr;
            const auto status = sqlite3_prepare_v2(db.get(), sql.c_str(), -1, &value, tail);
            Statement stmt(value, sqlite3_finalize);
            check(status);
            return stmt;
        }

        Result rows(const Statement& statement, size_t max, int textLimit = 800) const {
            if (!statement) throw std::invalid_argument("Enter one SQLite SELECT statement.");
            Result result;
            const auto count = sqlite3_column_count(statement.get());
            for (int i = 0; i < count; ++i) result.columns.emplace_back(sqlite3_column_name(statement.get(), i));
            int status;
            while ((status = sqlite3_step(statement.get())) == SQLITE_ROW) {
                if (result.rows.size() == max) { result.truncated = true; return result; }
                std::vector<std::string> row;
                std::vector<bool> nulls;
                for (int i = 0; i < count; ++i) {
                    const auto type = sqlite3_column_type(statement.get(), i);
                    nulls.push_back(type == SQLITE_NULL);
                    if (type == SQLITE_NULL) { row.emplace_back("NULL"); continue; }
                    if (type == SQLITE_BLOB) {
                        const auto* bytes = static_cast<const unsigned char*>(sqlite3_column_blob(statement.get(), i));
                        const auto length = sqlite3_column_bytes(statement.get(), i);
                        std::string value = "X'";
                        constexpr char hex[] = "0123456789ABCDEF";
                        for (int j = 0; j < std::min(length, 32); ++j) {
                            value += hex[bytes[j] >> 4]; value += hex[bytes[j] & 15];
                        }
                        row.emplace_back(value + "'" + (length > 32 ? "…" : "") + " · " + std::to_string(length) + " bytes");
                        continue;
                    }
                    const auto value = reinterpret_cast<const char*>(sqlite3_column_text(statement.get(), i));
                    const auto length = sqlite3_column_bytes(statement.get(), i);
                    if (!value) { row.emplace_back(); continue; }
                    int limit = std::min(length, textLimit);
                    while (limit < length && limit > 0 && (static_cast<unsigned char>(value[limit]) & 0xc0) == 0x80) --limit;
                    std::string text(value, limit);
                    for (size_t position = 0; (position = text.find('\0', position)) != std::string::npos; position += 2)
                        text.replace(position, 1, "\\0");
                    std::unique_ptr<char, decltype(&g_free)> valid(g_utf8_make_valid(text.c_str(), text.size()), g_free);
                    row.emplace_back(valid.get());
                    if (limit < length) row.back() += "…";
                }
                result.rows.push_back(std::move(row));
                result.nullColumns.push_back(std::move(nulls));
            }
            if (status != SQLITE_DONE) check(status);
            return result;
        }
    };

    static std::string identifier(std::string_view name) {
        std::string quoted = "\"";
        for (char ch : name) { if (ch == '"') quoted += '"'; quoted += ch; }
        return quoted + '"';
    }

    static Result columns(const Connection& connection, const Relation& relation) {
        return connection.rows(connection.prepare("PRAGMA main.table_xinfo(" + identifier(relation.name) + ")"),
            2000, std::numeric_limits<int>::max());
    }

public:
    explicit SqliteWorkspace(std::filesystem::path file) : path(std::filesystem::absolute(std::move(file))) {
        const auto identity = fileIdentity(path);
        if (!identity) throw std::invalid_argument("Choose an existing SQLite database file.");
        openedIdentity = *identity;
        openedPath = std::filesystem::weakly_canonical(path);
    }

    std::string name() const { return path.filename().string(); }

    // Saved connections store the file path; SQLite files carry no password.
    static SplitAddress splitPassword(const std::string& file) {
        if (file.empty() || file.find('\0') != std::string::npos) throw std::invalid_argument("Choose a SQLite database file.");
        return {std::filesystem::absolute(file).string(), {}};
    }
    static std::string withPassword(const std::string& file, const std::string&) { return file; }
    static bool signsIn(const std::string&) { return false; }

    bool protectsExportDestination(const std::filesystem::path& destination) const {
        std::error_code error;
        const auto target = std::filesystem::weakly_canonical(destination, error);
        if (fileIdentity(destination) == openedIdentity) return true;
        for (const char* suffix : {"", "-wal", "-shm", "-journal"}) {
            const auto original = std::filesystem::path(path.string() + suffix);
            const auto resolved = std::filesystem::path(openedPath.string() + suffix);
            if (destination == original || target == resolved ||
                std::filesystem::equivalent(resolved, destination, error)) return true;
        }
        return false;
    }

    Result checkIntegrity(GCancellable* cancel) const {
        Connection connection(*this, cancel);
        auto result = connection.rows(connection.prepare("PRAGMA main.integrity_check(21)"), 20);
        if (result.rows.empty()) throw std::runtime_error("SQLite returned no integrity result.");
        return result;
    }

    // Pages per table and index from dbstat, or counted from the file's pages when this build has no dbstat, plus the
    // file's page totals (README, SQLite space).
    // countPages skips dbstat, so checks can compare the two.
    SqliteSpace::Measure space(GCancellable* cancel, bool countPages = false) const {
        Connection connection(*this, cancel);
        connection.deadline = g_get_monotonic_time() + 60 * G_TIME_SPAN_SECOND;
        // The read transaction holds a shared lock from the first read, so no writer commits while pages are counted.
        connection.check(sqlite3_exec(connection.db.get(), "BEGIN", nullptr, nullptr, nullptr));
        const auto catalog = connection.rows(connection.prepare(
            "SELECT name, type, tbl_name, rootpage FROM main.sqlite_schema WHERE type IN ('table', 'index')"), 100000, std::numeric_limits<int>::max());
        std::map<std::string, std::pair<std::string, std::string>> owners{{"sqlite_schema", {"internal", ""}}, {"sqlite_master", {"internal", ""}}};
        std::map<long long, std::string> roots{{1, "sqlite_schema"}};
        for (const auto& row : catalog.rows) {
            const auto kind = row[0].starts_with("sqlite_") && row[1] == "table" ? std::string("internal") : row[1];
            owners[row[0]] = {kind, kind == "internal" ? "" : row[2]};
            if (const auto root = std::atoll(row[3].c_str()); root > 0) roots[root] = row[0];
        }
        auto pragma = [&](const char* name) { return std::atoll(connection.rows(connection.prepare(std::string("PRAGMA main.") + name), 1).rows.at(0).at(0).c_str()); };
        SqliteSpace::Measure measure;
        measure.pageSize = pragma("page_size");
        measure.pageCount = pragma("page_count");
        measure.freePages = pragma("freelist_count");
        measure.journal = connection.rows(connection.prepare("PRAGMA main.journal_mode"), 1).rows.at(0).at(0);
        measure.autoVacuum = SqliteSpace::autoVacuumName(pragma("auto_vacuum"));
        measure.fileBytes = static_cast<long long>(std::filesystem::file_size(path));
        sqlite3_stmt* raw = nullptr;
        if (!countPages && sqlite3_prepare_v2(connection.db.get(), SqliteSpace::dbstatQuery, -1, &raw, nullptr) == SQLITE_OK) {
            Statement statement(raw, sqlite3_finalize);
            int status;
            while ((status = sqlite3_step(statement.get())) == SQLITE_ROW) {
                const std::string name = reinterpret_cast<const char*>(sqlite3_column_text(statement.get(), 0));
                const auto owner = owners.contains(name) ? owners[name] : std::pair<std::string, std::string>{"internal", ""};
                measure.items.push_back({name, owner.first, owner.second, sqlite3_column_int64(statement.get(), 1),
                    sqlite3_column_int64(statement.get(), 2), sqlite3_column_int64(statement.get(), 3), sqlite3_column_int64(statement.get(), 4)});
            }
            if (status != SQLITE_DONE) connection.check(status);
            return measure;
        }
        sqlite3_finalize(raw);
        // No dbstat in this build: count each b-tree's pages from the file itself, unless a write-ahead log still holds
        // pages the file doesn't have yet.
        std::error_code missing;
        if (std::filesystem::file_size(path.string() + "-wal", missing) > 0 && !missing) {
            measure.measured = false;
            measure.reason = "The write-ahead log holds changes the file doesn't have yet, so per-table sizes can't be counted until it is checkpointed. File totals are shown.";
            return measure;
        }
        std::unique_ptr<FILE, decltype(&fclose)> file(fopen(path.c_str(), "rb"), fclose);
        unsigned char header[100];
        if (!file || fread(header, 1, sizeof header, file.get()) != sizeof header) throw std::runtime_error("Could not read the SQLite file header.");
        std::vector<long long> starts;
        for (const auto& [root, _] : roots) starts.push_back(root);
        const auto counted = SqliteSpace::walkPages(file.get(), measure.pageSize, header[20], starts, measure.pageCount, cancel);
        for (const auto& [root, name] : roots) {
            const auto owner = owners.contains(name) ? owners[name] : std::pair<std::string, std::string>{"internal", ""};
            const auto& count = counted.at(root);
            measure.items.push_back({name, owner.first, owner.second, count.pages, count.pages * measure.pageSize, count.unused, count.payload});
        }
        return measure;
    }

    // The build's features, the file's settings and virtual tables, and the quick and foreign-key checks (README, SQLite
    // capabilities).
    SqliteCapabilities::Reading capabilities(GCancellable* cancel) const {
        Connection connection(*this, cancel);
        connection.deadline = g_get_monotonic_time() + 60 * G_TIME_SPAN_SECOND;
        SqliteCapabilities::Reading reading;
        reading.version = sqlite3_libversion();
        for (const auto& row : connection.rows(connection.prepare("PRAGMA compile_options"), 1000).rows) reading.options.push_back(row[0]);
        for (const auto& name : SqliteCapabilities::settingNames) {
            const auto value = connection.rows(connection.prepare("PRAGMA main." + name), 1);
            reading.settings[name] = value.rows.empty() ? "" : value.rows[0][0];
        }
        for (const auto& row : connection.rows(connection.prepare(
                "SELECT name, sql FROM main.sqlite_schema WHERE type = 'table' AND sql LIKE 'CREATE VIRTUAL TABLE%' ORDER BY name"), 10000,
                std::numeric_limits<int>::max()).rows)
            reading.virtualTables.push_back({row[0], SqliteCapabilities::moduleOf(row[1])});
        for (const auto& row : connection.rows(connection.prepare("PRAGMA main.quick_check(20)"), 20).rows) reading.quickCheck.push_back(row[0]);
        for (const auto& row : connection.rows(connection.prepare("PRAGMA main.foreign_key_check"), 200).rows)
            reading.foreignKeyProblems.push_back({row[0], row[1], row[2], row[3]});
        return reading;
    }

    // The file's full-text tables and whether this build has FTS5 (README, SQLite search).
    SqliteSearch::Reading searchTables(GCancellable* cancel) const {
        Connection connection(*this, cancel);
        SqliteSearch::Reading reading;
        for (const auto& row : connection.rows(connection.prepare("PRAGMA compile_options"), 1000).rows)
            if (row[0] == "ENABLE_FTS5") reading.fts5 = true;
        const auto found = connection.rows(connection.prepare(
            "SELECT name, sql FROM main.sqlite_schema WHERE type = 'table' AND sql LIKE 'CREATE VIRTUAL TABLE%' ORDER BY name"), 10000,
            std::numeric_limits<int>::max());
        for (const auto& row : found.rows) {
            const auto module = SqliteCapabilities::moduleOf(row[1]);
            if (module != "fts5" && module != "fts4" && module != "fts3") continue;
            SqliteSearch::Table table{row[0], module, {}, SqliteSearch::option(row[1], "tokenize").value_or(module == "fts5" ? "unicode61" : "simple"),
                SqliteSearch::option(row[1], "content"), -1};
            try {
                table.columns = searchColumns(connection, row[0]);
                const auto count = connection.rows(connection.prepare("SELECT count(*) FROM main." + identifier(row[0])), 1);
                if (!count.rows.empty()) table.rows = std::stoll(count.rows[0][0]);
            } catch (const std::runtime_error&) {
                if (cancel && g_cancellable_is_cancelled(cancel)) throw;
            }
            reading.tables.push_back(std::move(table));
        }
        return reading;
    }

    static std::vector<std::string> searchColumns(const Connection& connection, const std::string& table) {
        std::vector<std::string> names;
        for (const auto& row : connection.rows(connection.prepare("PRAGMA main.table_info(" + identifier(table) + ")"), 2000).rows) names.push_back(row[1]);
        return names;
    }

    // An FTS5 MATCH query on one table, best match first by bm25, with snippet() marking the matched terms in brackets
    // (README, SQLite search). The query text is bound, never spliced into the SQL.
    SearchHits::Search fullText(const std::string& table, const std::string& query, int limit, GCancellable* cancel) const {
        if (query.find_first_not_of(" \t\r\n") == std::string::npos || query.find('\0') != std::string::npos)
            throw std::invalid_argument("Enter what to search for.");
        Connection connection(*this, cancel);
        const auto columns = searchColumns(connection, table);
        if (columns.empty()) throw std::invalid_argument(table + " isn't a full-text table in this file.");
        const auto id = identifier(table);
        std::vector<std::string> shown(columns.begin(), columns.begin() + static_cast<long>(std::min<size_t>(4, columns.size())));
        std::string select = "SELECT rowid, bm25(" + id + "), snippet(" + id + ", -1, '[', ']', '…', 12)";
        for (const auto& c : shown) select += ", " + identifier(c);
        select += " FROM main." + id + " WHERE " + id + " MATCH ?1 ORDER BY rank LIMIT " + std::to_string(std::clamp(limit, 1, 200));
        const auto started = g_get_monotonic_time();
        auto stmt = connection.prepare(select);
        sqlite3_bind_text(stmt.get(), 1, query.c_str(), static_cast<int>(query.size()), SQLITE_TRANSIENT);
        SearchHits::Search search{"Text", table, query, "bm25", true, {}, 0};
        auto text = [&](int i) {
            const auto value = reinterpret_cast<const char*>(sqlite3_column_text(stmt.get(), i));
            return value ? std::string(value, static_cast<size_t>(sqlite3_column_bytes(stmt.get(), i))) : std::string();
        };
        int status;
        while ((status = sqlite3_step(stmt.get())) == SQLITE_ROW) {
            SearchHits::Hit hit;
            hit.key = text(0);
            hit.score = sqlite3_column_double(stmt.get(), 1);
            hit.snippet = sqlite3_column_type(stmt.get(), 2) == SQLITE_NULL ? "" : SqliteSearch::marked(text(2));
            for (size_t i = 0; i < shown.size(); ++i) {
                const auto column = static_cast<int>(3 + i);
                hit.fields.emplace_back(shown[i], sqlite3_column_type(stmt.get(), column) == SQLITE_NULL ? "" : SearchHits::clip(text(column), 160));
            }
            std::string first;
            for (const auto& [name, value] : hit.fields) if (!value.empty()) { first = value; break; }
            hit.label = first.empty() ? "rowid " + hit.key : SearchHits::clip(first, 48);
            search.hits.push_back(std::move(hit));
        }
        if (status != SQLITE_DONE) {
            if (status == SQLITE_ERROR) throw std::invalid_argument(std::string("SQLite couldn't read that search: ") + sqlite3_errmsg(connection.db.get()));
            connection.check(status);
        }
        search.milliseconds = SearchHits::since(started);
        return search;
    }

private:
    struct TableKind { std::string name, type; long long columns = -1; bool withoutRowid = false, strict = false; };

    static std::map<std::string, std::string> tableSql(const Connection& connection) {
        std::map<std::string, std::string> sql;
        for (const auto& row : connection.rows(connection.prepare(
                "SELECT name, coalesce(sql, '') FROM main.sqlite_schema WHERE type = 'table' AND substr(name, 1, 7) <> 'sqlite_'"),
                100000, std::numeric_limits<int>::max()).rows) sql[row[0]] = row[1];
        return sql;
    }

    // The file's tables as PRAGMA table_list names them (table, virtual or shadow), or from sqlite_schema before SQLite 3.37.
    static std::pair<std::vector<TableKind>, bool> tableKinds(const Connection& connection, const std::map<std::string, std::string>& sqlOf) {
        std::vector<TableKind> tables;
        sqlite3_stmt* raw = nullptr;
        if (sqlite3_prepare_v2(connection.db.get(), "PRAGMA main.table_list", -1, &raw, nullptr) == SQLITE_OK && raw) {
            Statement statement(raw, sqlite3_finalize);
            const auto list = connection.rows(statement, 100000, std::numeric_limits<int>::max());
            for (const auto& row : list.rows) {
                if (row[1].starts_with("sqlite_") || row[2] == "view") continue;
                tables.push_back({row[1], row[2], std::atoll(row[3].c_str()), row[4] != "0", row[5] != "0"});
            }
            std::ranges::sort(tables, [](const auto& a, const auto& b) { return g_ascii_strcasecmp(a.name.c_str(), b.name.c_str()) < 0; });
            return {tables, true};
        }
        sqlite3_finalize(raw);
        for (const auto& [name, sql] : sqlOf) {
            const auto [strict, withoutRowid] = SqliteTraits::options(sql);
            tables.push_back({name, g_ascii_strncasecmp(sql.c_str(), "CREATE VIRTUAL", 14) == 0 ? "virtual" : "table", -1, withoutRowid, strict});
        }
        std::ranges::sort(tables, [](const auto& a, const auto& b) { return g_ascii_strcasecmp(a.name.c_str(), b.name.c_str()) < 0; });
        return {tables, false};
    }

    static std::string columnText(sqlite3_stmt* statement, int column) {
        const auto value = reinterpret_cast<const char*>(sqlite3_column_text(statement, column));
        return value ? std::string(value, static_cast<size_t>(sqlite3_column_bytes(statement, column))) : std::string();
    }

public:
    // The file's JSON columns, found with json_valid over a sample of each table, and when a column is given, the value
    // at `position` among its JSON values as json_tree nodes (README, SQLite JSON).
    SqliteJson::Reading json(const std::string& table, const std::string& column, long long position, GCancellable* cancel) const {
        Connection connection(*this, cancel);
        connection.deadline = g_get_monotonic_time() + 60 * G_TIME_SPAN_SECOND;
        SqliteJson::Reading reading;
        reading.version = sqlite3_libversion();
        sqlite3_stmt* probe = nullptr;
        const auto probed = sqlite3_prepare_v2(connection.db.get(), "SELECT json_valid('[]')", -1, &probe, nullptr);
        sqlite3_finalize(probe);
        if (probed != SQLITE_OK) {
            if (std::string_view(sqlite3_errmsg(connection.db.get())).find("no such function") == std::string_view::npos) connection.check(probed);
            reading.available = false;
            return reading;
        }
        for (const auto& kind : tableKinds(connection, tableSql(connection)).first) {
            if (kind.type != "table" || reading.columns.size() >= 400) continue;
            const auto info = connection.rows(connection.prepare("PRAGMA main.table_xinfo(" + identifier(kind.name) + ")"), 2000, std::numeric_limits<int>::max());
            for (const auto& row : info.rows) {
                if (row[6] == "1") continue;
                if (cancel && g_cancellable_is_cancelled(cancel)) throw std::runtime_error("SQLite read canceled.");
                const auto counts = connection.rows(connection.prepare(SqliteJson::sampleQuery(identifier(kind.name), identifier(row[1]))), 1);
                reading.columns.push_back({kind.name, row[1], row[2], std::atoll(counts.rows.at(0)[0].c_str()),
                    std::atoll(counts.rows.at(0)[1].c_str()), std::atoll(counts.rows.at(0)[2].c_str())});
            }
        }
        if (table.empty() || column.empty()) return reading;
        const auto known = std::ranges::find_if(reading.columns, [&](const auto& c) { return c.table == table && c.name == column; });
        reading.chosen = known != reading.columns.end() ? *known : SqliteJson::Column{table, column, "", 0, 0, 0};
        reading.position = std::max(0LL, position);
        auto values = connection.prepare("SELECT v FROM (SELECT " + identifier(column) + " AS v FROM main." + identifier(table) +
            ") WHERE typeof(v) = 'text' AND json_valid(v) LIMIT 2 OFFSET ?1");
        sqlite3_bind_int64(values.get(), 1, reading.position);
        std::optional<std::string> value;
        int status = sqlite3_step(values.get());
        if (status == SQLITE_ROW) {
            value = columnText(values.get(), 0);
            status = sqlite3_step(values.get());
            reading.moreValues = status == SQLITE_ROW;
        }
        if (status != SQLITE_ROW && status != SQLITE_DONE) connection.check(status);
        if (!value) return reading;
        reading.valueBytes = static_cast<long long>(value->size());
        auto tree = connection.prepare("SELECT id, coalesce(parent, -1), coalesce(key, ''), type, coalesce(atom, ''), fullkey FROM json_tree(?1) ORDER BY id LIMIT " +
            std::to_string(SqliteJson::nodeLimit + 1));
        sqlite3_bind_text(tree.get(), 1, value->c_str(), static_cast<int>(value->size()), SQLITE_TRANSIENT);
        while ((status = sqlite3_step(tree.get())) == SQLITE_ROW) {
            if (reading.nodes.size() == SqliteJson::nodeLimit) { reading.truncated = true; break; }
            reading.nodes.push_back({sqlite3_column_int64(tree.get(), 0), sqlite3_column_int64(tree.get(), 1), columnText(tree.get(), 2),
                columnText(tree.get(), 3), columnText(tree.get(), 4), columnText(tree.get(), 5)});
        }
        if (status != SQLITE_ROW && status != SQLITE_DONE) connection.check(status);
        return reading;
    }

    // The file's R*Tree tables from their definitions, and when this build has R*Tree, the entries of one table (README,
    // SQLite R*Tree). x and y are the dimensions to draw.
    SqliteRtree::Reading rtree(const std::string& table, int x, int y, GCancellable* cancel) const {
        Connection connection(*this, cancel);
        connection.deadline = g_get_monotonic_time() + 60 * G_TIME_SPAN_SECOND;
        SqliteRtree::Reading reading;
        for (const auto& row : connection.rows(connection.prepare("PRAGMA compile_options"), 1000).rows)
            if (row[0] == "ENABLE_RTREE") reading.compiled = true;
        for (const auto& row : connection.rows(connection.prepare(
                "SELECT name, sql FROM main.sqlite_schema WHERE type = 'table' AND sql LIKE 'CREATE VIRTUAL TABLE%' ORDER BY name"), 10000,
                std::numeric_limits<int>::max()).rows) {
            const auto module = SqliteCapabilities::moduleOf(row[1]);
            if (module == "rtree" || module == "rtree_i32") reading.tables.push_back(SqliteRtree::parse(row[0], module, row[1]));
        }
        for (auto& t : reading.tables) {
            if (!reading.compiled) break;
            if (!t.problem.empty()) continue;
            try {
                t.rows = std::atoll(connection.rows(connection.prepare("SELECT count(*) FROM main." + identifier(t.name)), 1).rows.at(0).at(0).c_str());
            } catch (const std::runtime_error& error) {
                if (cancel && g_cancellable_is_cancelled(cancel)) throw;
                if (std::string_view(error.what()).find("no such module") != std::string_view::npos) reading.compiled = false;
                else t.problem = error.what();
            }
        }
        const auto match = std::ranges::find(reading.tables, table, &SqliteRtree::Table::name);
        if (match != reading.tables.end()) reading.chosen = *match;
        else if (!reading.tables.empty()) reading.chosen = reading.tables.front();
        if (!reading.chosen || !reading.chosen->problem.empty() || !reading.compiled) return reading;
        const auto& chosen = *reading.chosen;
        const int dimensions = static_cast<int>(chosen.dimensions.size());
        reading.x = std::clamp(x, 0, dimensions - 1);
        if (dimensions < 2) reading.y = 0;
        else {
            const int picked = std::clamp(y, 0, dimensions - 1);
            reading.y = picked != reading.x ? picked : (reading.x + 1) % dimensions;
        }
        std::string columns = identifier(chosen.id);
        for (const auto& [lo, hi] : chosen.dimensions) columns += ", " + identifier(lo) + ", " + identifier(hi);
        auto statement = connection.prepare("SELECT " + columns + " FROM main." + identifier(chosen.name) + " ORDER BY 1 LIMIT " +
            std::to_string(SqliteRtree::entryLimit + 1));
        int status;
        while ((status = sqlite3_step(statement.get())) == SQLITE_ROW) {
            if (reading.entries.size() == SqliteRtree::entryLimit) { reading.truncated = true; break; }
            SqliteRtree::Entry entry{sqlite3_column_int64(statement.get(), 0), {}, {}};
            for (int d = 0; d < dimensions; ++d) {
                entry.min.push_back(sqlite3_column_double(statement.get(), 1 + 2 * d));
                entry.max.push_back(sqlite3_column_double(statement.get(), 2 + 2 * d));
            }
            reading.entries.push_back(std::move(entry));
        }
        if (status != SQLITE_ROW && status != SQLITE_DONE) connection.check(status);
        return reading;
    }

    // Each table's traits (STRICT, WITHOUT ROWID, generated columns, AUTOINCREMENT) and each index's sqlite_stat1
    // statistics when ANALYZE has run (README, SQLite table traits).
    SqliteTraits::Reading traits(GCancellable* cancel) const {
        Connection connection(*this, cancel);
        connection.deadline = g_get_monotonic_time() + 60 * G_TIME_SPAN_SECOND;
        SqliteTraits::Reading reading;
        const auto sqlOf = tableSql(connection);
        const auto [tables, tableList] = tableKinds(connection, sqlOf);
        reading.tableList = tableList;
        std::set<std::string> internals;
        for (const auto& row : connection.rows(connection.prepare(
                "SELECT name FROM main.sqlite_schema WHERE type = 'table' AND substr(name, 1, 7) = 'sqlite_'"), 1000).rows) internals.insert(row[0]);
        std::map<std::string, long long> sequences;
        if (internals.contains("sqlite_sequence")) {
            const auto list = connection.rows(connection.prepare("SELECT name, seq FROM main.sqlite_sequence"), 100000, std::numeric_limits<int>::max());
            for (size_t i = 0; i < list.rows.size(); ++i) if (!list.isNull(i, 0)) sequences[list.rows[i][0]] = std::atoll(list.rows[i][1].c_str());
        }
        for (const auto& kind : tables) {
            if (cancel && g_cancellable_is_cancelled(cancel)) throw std::runtime_error("SQLite read canceled.");
            SqliteTraits::TableTraits traits{kind.name, kind.type, kind.strict, kind.withoutRowid, {}, {}, false, std::nullopt, kind.columns};
            if (kind.type != "virtual") {
                traits.columns = 0;
                for (const auto& row : connection.rows(connection.prepare("PRAGMA main.table_xinfo(" + identifier(kind.name) + ")"), 4000,
                        std::numeric_limits<int>::max()).rows) {
                    if (row[6] == "1") continue;
                    ++traits.columns;
                    if (row[6] == "2") traits.virtualColumns.push_back(row[1]);
                    if (row[6] == "3") traits.storedColumns.push_back(row[1]);
                }
            }
            const auto sql = sqlOf.contains(kind.name) ? sqlOf.at(kind.name) : std::string();
            traits.autoincrement = kind.type == "table" && (SqliteTraits::declaresAutoincrement(sql) || sequences.contains(kind.name));
            if (sequences.contains(kind.name)) traits.sequence = sequences.at(kind.name);
            reading.tables.push_back(std::move(traits));
        }
        reading.analyzed = internals.contains("sqlite_stat1");
        std::map<std::string, std::string> stats;
        if (reading.analyzed)
            for (const auto& row : connection.rows(connection.prepare("SELECT idx, stat FROM main.sqlite_stat1 WHERE idx IS NOT NULL AND stat IS NOT NULL"),
                    100000, std::numeric_limits<int>::max()).rows) stats[row[0]] = row[1];
        const auto indexes = connection.rows(connection.prepare("SELECT name, tbl_name FROM main.sqlite_schema WHERE type = 'index' ORDER BY tbl_name, name"),
            100000, std::numeric_limits<int>::max());
        for (const auto& index : indexes.rows) {
            std::string columns;
            const auto terms = connection.rows(connection.prepare("PRAGMA main.index_info(" + identifier(index[0]) + ")"), 2000, std::numeric_limits<int>::max());
            for (size_t i = 0; i < terms.rows.size(); ++i) columns += (columns.empty() ? "" : ", ") + (terms.isNull(i, 2) ? std::string("(expression)") : terms.rows[i][2]);
            if (const auto stat = stats.find(index[0]); stat != stats.end()) {
                auto [count, perValue] = SqliteTraits::parseStat(stat->second);
                reading.indexes.push_back({index[1], index[0], columns, count, std::move(perValue)});
            } else reading.unanalyzed.push_back({index[1], index[0], columns});
        }
        return reading;
    }

    // Every trigger and view with its definition, and the tables each view reads: SQLite reports each table it would read
    // to the authorizer while preparing SELECT * from the view, which is never run (README, SQLite triggers and views).
    SqliteTriggers::Reading triggersAndViews(GCancellable* cancel) const {
        Connection connection(*this, cancel);
        SqliteTriggers::Reading reading;
        const auto objects = connection.rows(connection.prepare(
            "SELECT type, name, tbl_name, coalesce(sql, '') FROM main.sqlite_schema WHERE type IN ('trigger', 'view', 'table') ORDER BY name COLLATE NOCASE, name"),
            100000, std::numeric_limits<int>::max());
        std::set<std::string> viewNames;
        for (const auto& row : objects.rows) {
            if (row[0] == "table" && !row[1].starts_with("sqlite_")) reading.tables.push_back(row[1]);
            if (row[0] == "view") { std::string lower = row[1]; for (auto& ch : lower) ch = static_cast<char>(g_ascii_tolower(ch)); viewNames.insert(lower); }
            if (row[0] == "trigger") reading.triggers.push_back(SqliteTriggers::parseTrigger(row[1], row[2], row[3]));
        }
        auto isView = [&](std::string name) { for (auto& ch : name) ch = static_cast<char>(g_ascii_tolower(ch)); return viewNames.contains(name); };
        std::vector<std::pair<std::string, std::string>> log;
        connection.check(sqlite3_set_authorizer(connection.db.get(), +[](void* state, int action, const char* first, const char* function,
                const char*, const char* origin) -> int {
            if (action == SQLITE_READ)
                static_cast<std::vector<std::pair<std::string, std::string>>*>(state)->emplace_back(first ? first : "", origin ? origin : "");
            if (action == SQLITE_SELECT || action == SQLITE_READ || action == SQLITE_RECURSIVE ||
                (action == SQLITE_FUNCTION && (!function || g_ascii_strcasecmp(function, "load_extension") != 0))) return SQLITE_OK;
            return SQLITE_DENY;
        }, &log));
        for (const auto& row : objects.rows) {
            if (row[0] != "view") continue;
            if (cancel && g_cancellable_is_cancelled(cancel)) throw std::runtime_error("SQLite read canceled.");
            log.clear();
            SqliteTriggers::View view{row[1], row[3], SqliteTriggers::viewSelect(row[3]), {}, {}, ""};
            sqlite3_stmt* raw = nullptr;
            const auto sql = "SELECT * FROM main." + identifier(row[1]);
            if (sqlite3_prepare_v2(connection.db.get(), sql.c_str(), -1, &raw, nullptr) != SQLITE_OK) view.problem = sqlite3_errmsg(connection.db.get());
            sqlite3_finalize(raw);
            std::set<std::string> seenReads, seenThrough;
            auto lower = [](std::string text) { for (auto& ch : text) ch = static_cast<char>(g_ascii_tolower(ch)); return text; };
            for (const auto& [read, origin] : log)
                if (!read.empty() && !isView(read) && seenReads.insert(lower(read)).second) view.reads.push_back(read);
            std::vector<std::string> candidates;
            for (const auto& [read, origin] : log) candidates.push_back(origin);
            for (const auto& [read, origin] : log) if (isView(read)) candidates.push_back(read);
            for (const auto& name : candidates)
                if (!name.empty() && lower(name) != lower(view.name) && seenThrough.insert(lower(name)).second) view.through.push_back(name);
            reading.views.push_back(std::move(view));
        }
        sqlite3_set_authorizer(connection.db.get(), nullptr, nullptr);
        return reading;
    }

    Overview discover(GCancellable* cancel) const {
        Connection connection(*this, cancel);
        const auto catalog = connection.rows(connection.prepare(
            "SELECT name,type,coalesce(sql,'') FROM main.sqlite_schema "
            "WHERE type IN ('table','view') AND substr(name,1,7) <> 'sqlite_' ORDER BY name COLLATE NOCASE, name"),
            10000, std::numeric_limits<int>::max());
        auto journal = connection.rows(connection.prepare("PRAGMA main.journal_mode"), 1);
        Overview overview{sqlite3_libversion(), journal.rows.at(0).at(0), std::filesystem::file_size(path), {}};
        for (const auto& row : catalog.rows) overview.relations.push_back({row[0], row[1], row[2]});
        return overview;
    }

    Result structure(const Relation& relation, GCancellable* cancel) const {
        Connection connection(*this, cancel);
        const auto raw = columns(connection, relation);
        Result view;
        view.columns = {"Column", "Declared type", "NOT NULL", "Default", "PK", "Storage"};
        for (size_t i = 0; i < raw.rows.size(); ++i) {
            const auto& row = raw.rows[i];
            const auto storage = row[6] == "1" ? "Hidden" : row[6] == "2" ? "Virtual generated" : row[6] == "3" ? "Stored generated" : "Stored";
            view.rows.push_back({row[1], row[2], row[3] == "0" ? "False" : "True", row[4], row[5], storage});
            view.nullColumns.push_back({false, false, false, raw.isNull(i, 4), false, false});
        }
        return view;
    }

    Result indexes(const Relation& relation, GCancellable* cancel) const {
        Connection connection(*this, cancel);
        connection.check(sqlite3_exec(connection.db.get(), "BEGIN", nullptr, nullptr, nullptr));
        const auto list = connection.rows(connection.prepare("PRAGMA main.index_list(" + identifier(relation.name) + ")"),
            2000, std::numeric_limits<int>::max());
        Result output;
        output.columns = {"Index", "Position", "Column or expression", "Order", "Collation", "Unique", "Origin", "Partial"};
        output.truncated = list.truncated;
        for (const auto& index : list.rows) {
            if (cancel && g_cancellable_is_cancelled(cancel)) throw std::runtime_error("SQLite read canceled.");
            const auto origin = index[3] == "pk" ? "Primary key" : index[3] == "u" ? "Unique constraint" : "Explicit";
            const auto terms = connection.rows(connection.prepare("PRAGMA main.index_xinfo(" + identifier(index[1]) + ")"),
                4000, std::numeric_limits<int>::max());
            for (size_t position = 0; position < terms.rows.size(); ++position) {
                const auto& term = terms.rows[position];
                if (term[5] != "1") continue;
                if (output.rows.size() == 2000) { output.truncated = true; return output; }
                const auto column = terms.isNull(position, 2) ? (term[1] == "-1" ? "(rowid)" : "(expression)") : term[2];
                output.rows.push_back({index[1], std::to_string(std::stoi(term[0]) + 1), column, term[3] == "1" ? "DESC" : "ASC",
                    term[4], index[2] == "1" ? "Yes" : "No", origin, index[4] == "1" ? "Yes" : "No"});
                output.nullColumns.push_back({false, false, false, false, terms.isNull(position, 4), false, false, false});
            }
            output.truncated = output.truncated || terms.truncated;
        }
        return output;
    }

    Result foreignKeys(const Relation& relation, GCancellable* cancel) const {
        Connection connection(*this, cancel);
        const auto raw = connection.rows(connection.prepare("PRAGMA main.foreign_key_list(" + identifier(relation.name) + ")"),
            2000, std::numeric_limits<int>::max());
        Result output;
        output.columns = {"Constraint", "Position", "Column", "Target table", "Target column", "On update", "On delete"};
        output.truncated = raw.truncated;
        for (size_t position = 0; position < raw.rows.size(); ++position) {
            const auto& row = raw.rows[position];
            output.rows.push_back({row[0], std::to_string(std::stoi(row[1]) + 1), row[3], row[2],
                raw.isNull(position, 4) ? "(parent primary key)" : row[4], row[5], row[6]});
        }
        return output;
    }

    Result browse(const Relation& relation, unsigned page, GCancellable* cancel) const {
        Connection connection(*this, cancel);
        const auto schema = columns(connection, relation);
        std::map<int, std::string> keys;
        for (const auto& row : schema.rows) if (row[5] != "0") keys.emplace(std::stoi(row[5]), identifier(row[1]));
        std::string order;
        for (const auto& [position, key] : keys) order += (position == keys.begin()->first ? " ORDER BY " : ", ") + key;
        const auto tail = " LIMIT " + std::to_string(pageSize + 1) + " OFFSET " + std::to_string(uint64_t{page} * pageSize);
        return connection.rows(connection.prepare("SELECT * FROM main." + identifier(relation.name) + order + tail), pageSize);
    }

    Result query(const std::string& text, bool plan, GCancellable* cancel) const {
        if (text.find('\0') != std::string::npos || text.size() > 128 * 1024)
            throw std::invalid_argument("Enter a SQLite SELECT statement under 128 KB.");
        Connection connection(*this, cancel);
        bool denied = false;
        connection.check(sqlite3_set_authorizer(connection.db.get(), +[](void* state, int action, const char*, const char* function,
                const char*, const char*) -> int {
            if (action == SQLITE_SELECT || action == SQLITE_READ || action == SQLITE_RECURSIVE ||
                (action == SQLITE_FUNCTION && (!function || g_ascii_strcasecmp(function, "load_extension") != 0))) return SQLITE_OK;
            *static_cast<bool*>(state) = true;
            return SQLITE_DENY;
        }, &denied));
        const char* tail = nullptr;
        const auto source = plan ? "EXPLAIN QUERY PLAN " + text : text;
        try {
            auto stmt = connection.prepare(source, &tail);
            if (!stmt || !sqlite3_stmt_readonly(stmt.get())) throw std::invalid_argument("Enter one SQLite SELECT statement.");
            if (tail && connection.prepare(tail)) throw std::invalid_argument("Run one SQLite statement at a time.");
            return connection.rows(stmt, 200);
        } catch (const std::runtime_error&) {
            if (denied) throw std::invalid_argument("The read-only SQLite workspace allows SELECT and EXPLAIN.");
            throw;
        }
    }
};
