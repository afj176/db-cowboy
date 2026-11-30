#pragma once

#include "engine_uri.hpp"

#include "database.hpp"
#include "sqlite_space.hpp"
#include "sqlite_capabilities.hpp"

#include <gio/gio.h>
#include <sqlite3.h>

#include <filesystem>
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
