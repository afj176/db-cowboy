#pragma once
#include "system_ca.hpp"

#include "relation_bookmark.hpp"

#include "sql_language.hpp"
#include "vector_lens.hpp"
#include "vector_experiments.hpp"
#include "vector_investigation.hpp"
#include "extension_insight.hpp"

#include <libpq-fe.h>
#include <glib.h>
#include <json-glib/json-glib.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <functional>
#include <memory>
#include <map>
#include <mutex>
#include <limits>
#include <cerrno>
#include <cctype>
#include <cstdlib>
#include <poll.h>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

struct PostgresStatementError : std::runtime_error {
    int position;
    std::optional<size_t> statement;

    PostgresStatementError(const char* message, int position) : std::runtime_error(message), position(position) {}
};

struct RowEditAccess {
    bool insert, update, remove;
    bool operator==(const RowEditAccess&) const = default;
};

// Names of the built-in PostgreSQL types a result column most often has (pg_type OIDs are fixed for these).
inline const char* builtinTypeName(unsigned oid) {
    switch (oid) {
        case 16: return "bool"; case 17: return "bytea"; case 18: return "char"; case 19: return "name";
        case 20: return "int8"; case 21: return "int2"; case 23: return "int4"; case 25: return "text"; case 26: return "oid";
        case 114: return "json"; case 142: return "xml"; case 700: return "float4"; case 701: return "float8";
        case 869: return "inet"; case 1042: return "bpchar"; case 1043: return "varchar"; case 1082: return "date";
        case 1083: return "time"; case 1114: return "timestamp"; case 1184: return "timestamptz"; case 1186: return "interval";
        case 1266: return "timetz"; case 1700: return "numeric"; case 2950: return "uuid"; case 3802: return "jsonb";
        case 1000: return "bool[]"; case 1005: return "int2[]"; case 1007: return "int4[]"; case 1016: return "int8[]";
        case 1009: return "text[]"; case 1015: return "varchar[]"; case 1021: return "float4[]"; case 1022: return "float8[]";
        case 2205: return "regclass"; case 2206: return "regtype"; case 3769: return "regdictionary";
        default: return "";
    }
}

struct Result {
    std::vector<std::string> columns;
    // PostgreSQL type names for the grid's second header line ("int4", "text"); empty where unknown.
    std::vector<std::string> columnTypes;
    std::string serverVersion;
    std::vector<std::vector<std::string>> rows;
    bool truncated = false;
    std::string connectionLabel;
    std::vector<std::string> snapshots;
    long long affected = 0;
    bool committed = false;
    std::vector<std::vector<bool>> nullColumns;
    std::vector<std::string> primaryKey;
    std::optional<RowEditAccess> rowEditAccess;
    bool partialProjection = false;

    bool isNull(size_t row, size_t column) const {
        return row < nullColumns.size() && column < nullColumns[row].size() && nullColumns[row][column];
    }

    struct SessionCounts { size_t total, active, idle, waiting; };

    SessionCounts sessionCounts() const {
        const size_t state = std::ranges::find(columns, "state") - columns.begin();
        const size_t wait = std::ranges::find(columns, "wait_event_type") - columns.begin();
        SessionCounts counts{rows.size(), 0, 0, 0};
        for (const auto& row : rows) {
            if (state < row.size() && row[state] == "active") ++counts.active;
            if (state < row.size() && row[state].starts_with("idle")) ++counts.idle;
            if (wait < row.size() && row[wait] == "Lock") ++counts.waiting;
        }
        return counts;
    }

    std::string rowTextValues(size_t row) const {
        std::unique_ptr<JsonNode, decltype(&json_node_unref)> node(json_node_new(JSON_NODE_OBJECT), json_node_unref);
        auto values = json_object_new();
        json_node_take_object(node.get(), values);
        for (size_t column = 0; column < columns.size(); ++column)
            if (!isNull(row, column)) json_object_set_string_member(values, columns[column].c_str(), rows[row][column].c_str());
        std::unique_ptr<char, decltype(&g_free)> json(json_to_string(node.get(), false), g_free);
        return json.get();
    }

    std::string json(std::optional<size_t> row = std::nullopt) const {
        const std::set<std::string> original(columns.begin(), columns.end());
        std::set<std::string> used;
        std::vector<std::string> names;
        for (const auto& column : columns) {
            auto name = column;
            if (used.contains(name)) {
                int suffix = 2;
                do { name = column + "_" + std::to_string(suffix++); }
                while (original.contains(name) || used.contains(name));
            }
            used.insert(name);
            names.push_back(std::move(name));
        }
        auto object = [&](size_t index) {
            auto values = json_object_new();
            for (size_t column = 0; column < names.size(); ++column) {
                const auto name = names[column].c_str();
                if (isNull(index, column)) json_object_set_null_member(values, name);
                else json_object_set_string_member(values, name, rows[index][column].c_str());
            }
            return values;
        };
        std::unique_ptr<JsonNode, decltype(&json_node_unref)> node(json_node_new(row ? JSON_NODE_OBJECT : JSON_NODE_ARRAY), json_node_unref);
        if (row) {
            json_node_take_object(node.get(), object(*row));
        } else {
            auto values = json_array_new();
            for (size_t index = 0; index < rows.size(); ++index) json_array_add_object_element(values, object(index));
            json_node_take_array(node.get(), values);
        }
        std::unique_ptr<char, decltype(&g_free)> bytes(json_to_string(node.get(), true), g_free);
        return bytes.get();
    }

    std::string csv() const {
        std::string output;
        auto write = [&output](const std::vector<std::string>& values) {
            for (size_t i = 0; i < values.size(); ++i) {
                if (i != 0) output += ',';
                output += '"';
                for (char ch : values[i]) {
                    if (ch == '"') output += '"';
                    output += ch;
                }
                output += '"';
            }
            output += "\r\n";
        };
        write(columns);
        for (const auto& row : rows) write(row);
        return output;
    }

    std::string clipboardTable(const std::vector<size_t>& indices) const {
        std::string output;
        auto field = [&output](std::string_view value, bool separate) {
            if (separate) output += '\t';
            if (value.find_first_of("\t\r\n\"") == std::string_view::npos) {
                output += value;
                return;
            }
            output += '"';
            for (const auto character : value) {
                if (character == '"') output += '"';
                output += character;
            }
            output += '"';
        };
        for (size_t column = 0; column < columns.size(); ++column) field(columns[column], column != 0);
        for (const auto row : indices) {
            output += "\r\n";
            for (size_t column = 0; column < rows[row].size(); ++column)
                field(isNull(row, column) ? "NULL" : rows[row][column], column != 0);
        }
        return output;
    }
};

struct DatabaseHomeSnapshot {
    std::optional<Result> overview, largest, idle, extensions;
};

struct Relation {
    std::string schema;
    std::string name;
    std::string kind = "r";
    bool keyed = true;
    std::string objectId;
    bool editable() const { return kind == "r" || kind == "p"; }
    std::string rowEditNote(bool enabled, const std::optional<RowEditAccess>& access) const {
        if (!editable()) return "This relation is read-only in the table browser.";
        if (access && !access->insert && !access->update && !access->remove)
            return "This connection has no staged write access to this table.";
        if (!enabled) return "Enable row edits to stage changes.";
        if (!keyed) return "Updates and deletes require a primary key.";
        if (!access || (access->insert && access->update && access->remove)) return {};
        std::string allowed;
        for (const auto& [granted, action] : {std::pair{access->insert, "inserts"}, {access->update, "updates"}, {access->remove, "deletes"}}) {
            if (!granted) continue;
            if (!allowed.empty()) allowed += ", ";
            allowed += action;
        }
        return "This connection can stage " + allowed + ".";
    }
    bool operator==(const Relation&) const = default;
};

struct ForeignKeyLink {
    std::string name;
    Relation source;
    Relation target;
    std::string sourceColumns;
    std::string targetColumns;
};

struct RelationshipGraph {
    std::vector<ForeignKeyLink> links;
    bool truncated;
};

enum class ChangeKind { insert, update, remove };

struct RowFieldValue {
    std::string name;
    std::optional<std::string> text;
    bool operator==(const RowFieldValue&) const = default;
};

struct RowEditorColumn {
    std::string name, type;
    bool nullable, hasDefault;
};

struct RowChange {
    Relation relation;
    ChangeKind kind;
    std::string original;
    std::string values;
    std::optional<std::vector<RowFieldValue>> textValues;
    std::optional<std::vector<RowFieldValue>> rowSnapshot;
    std::vector<RowFieldValue> targetKey;

    bool targetsSameRow(const RowChange& other) const {
        if (kind == ChangeKind::insert || other.kind == ChangeKind::insert ||
            relation.schema != other.relation.schema || relation.name != other.relation.name) return false;
        if (!targetKey.empty() && !other.targetKey.empty()) return targetKey == other.targetKey;
        return original == other.original;
    }

    std::string reviewValues() const {
        if (!textValues) return values;
        if (textValues->empty()) return "Use column defaults";
        std::string summary;
        const auto describe = [](const std::optional<std::string>& text) -> std::string {
            if (!text) return "SQL NULL";
            std::unique_ptr<JsonNode, decltype(&json_node_free)> node(json_node_new(JSON_NODE_VALUE), json_node_free);
            json_node_set_string(node.get(), text->c_str());
            std::unique_ptr<char, decltype(&g_free)> quoted(json_to_string(node.get(), false), g_free);
            return quoted.get();
        };
        for (const auto& field : *textValues) {
            if (!summary.empty()) summary += "\n";
            summary += field.name + " = ";
            if (kind == ChangeKind::update && rowSnapshot) {
                const auto prior = std::ranges::find(*rowSnapshot, field.name, &RowFieldValue::name);
                if (prior != rowSnapshot->end()) summary += describe(prior->text) + " → ";
            }
            summary += describe(field.text);
        }
        return summary;
    }

    static std::string batchSummary(const std::vector<RowChange>& changes) {
        if (changes.empty()) return "No staged changes";
        const std::array kinds{std::pair{ChangeKind::insert, "insert"},
            std::pair{ChangeKind::update, "update"}, std::pair{ChangeKind::remove, "delete"}};
        auto description = std::to_string(changes.size()) + (changes.size() == 1 ? " staged change" : " staged changes");
        for (const auto& [kind, label] : kinds) {
            const auto count = std::count_if(changes.begin(), changes.end(), [kind](const auto& change) { return change.kind == kind; });
            if (count > 0) description += " · " + std::to_string(count) + " " + label + (count == 1 ? "" : "s");
        }
        return description;
    }
};

struct ExtensionInfo {
    std::string name, installed, available, schema, description;
    std::vector<std::string> requiresExtensions;
    bool operator==(const ExtensionInfo&) const = default;
};

enum class ExtensionAction { install, update, remove };

struct ExtensionPlan {
    ExtensionInfo target;
    ExtensionAction action;
    std::vector<std::string> missing;
    std::string sql;
    bool operator==(const ExtensionPlan&) const = default;
};

struct ExtensionFootprint {
    Result counts, columns, indexes;
};

struct VectorColumnInfo {
    std::string schema, table, column, storage, dimensions, indexes, typeSchema;
    std::string relationKind = "r";
    bool hnswAvailable = true;
    std::string label() const { return schema + "." + table + "." + column; }
    bool canExplore() const { return storage != "sparsevec"; }
    bool canDraftIndex() const {
        return indexes.empty() && hnswAvailable && (relationKind == "r" || relationKind == "p" || relationKind == "m");
    }
};

enum class VectorMetric { cosine, l2, innerProduct };

struct VectorInspection {
    Result scopes, coverage, rows;
    std::vector<std::string> primaryKey;
    std::string appliedScope, restoredFocus, restoredPin, notice;
    std::vector<std::pair<std::string, std::string>> labels;
    std::string appliedLabel;
    bool ranked = false;
};

struct VectorColumnHealth {
    struct Counts {
        long long rows{}, embedded{};
        long long missing() const { return rows - embedded; }
    };
    struct Space { std::string key, label; Counts counts; };
    struct Linked { std::string relation; Counts counts; };
    Counts totals;
    std::vector<Space> spaces;
    std::optional<Linked> linked;
    size_t sampleCount{}, zeroCount{};
    std::optional<std::pair<double, double>> norms;
    std::map<size_t, size_t> dimensions;
};

class SQLCancellation {
public:
    enum class Kind { sql, read, stagedChanges, extensionChange };
    const Kind kind;

private:
    std::mutex lock;
    bool requested = false, sealed = false;
    std::string backend;

public:
    explicit SQLCancellation(Kind kind = Kind::sql) : kind(kind) {}
    const std::string prefix = [] {
        std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free);
        return std::string("/* dbc-cancel ") + id.get() + " */ ";
    }();

    bool request() {
        std::lock_guard guard(lock);
        if (sealed || requested) return false;
        requested = true;
        return true;
    }

    void checkpoint(std::string pid = {}, bool sealing = false) {
        std::lock_guard guard(lock);
        if (requested) {
            if (kind == Kind::read) throw std::runtime_error("PostgreSQL read cancelled.");
            if (kind == Kind::stagedChanges) throw std::runtime_error("Staged changes cancelled. The transaction was not committed.");
            if (kind == Kind::extensionChange) throw std::runtime_error("Extension change cancelled. The transaction was not committed.");
            throw std::runtime_error("SQL run cancelled. The transaction was not committed.");
        }
        if (!pid.empty()) backend = std::move(pid);
        if (sealing) sealed = true;
    }

    void finish() {
        std::lock_guard guard(lock);
        sealed = true;
        backend.clear();
    }

    // The SQL worker keeps the transaction open until the signal request returns.
    bool dispatch(auto send) {
        std::lock_guard guard(lock);
        return requested && !sealed && !backend.empty() && send(backend, prefix);
    }
};

struct ConnectionProbeFailure : std::runtime_error {
    enum class Stage { ssh, reach, encryption, signIn, database };
    Stage stage;

    ConnectionProbeFailure(Stage stage, std::string details) : std::runtime_error(std::move(details)), stage(stage) {}

    const char* headline() const {
        switch (stage) {
        case Stage::ssh: return "Could not open the SSH tunnel";
        case Stage::reach: return "Could not reach PostgreSQL";
        case Stage::encryption: return "Could not establish encryption";
        case Stage::signIn: return "Could not sign in to PostgreSQL";
        case Stage::database: return "Could not open the database";
        }
        return "Connection test failed";
    }

    const char* advice() const {
        switch (stage) {
        case Stage::ssh: return "Check the bastion address and SSH credentials. If its recorded host key changed, verify the new key before resetting it.";
        case Stage::reach: return "Check the host, port, and network route. With SSH, the database endpoint must be reachable from the bastion.";
        case Stage::encryption: return "Check the TLS mode, server hostname, and certificate files against your database provider’s settings.";
        case Stage::signIn: return "Check the database user, password, and server access rules. Some users also require a client certificate.";
        case Stage::database: return "Check the database name and the user’s permission to connect.";
        }
        return "";
    }

    const char* actionTitle() const {
        switch (stage) {
        case Stage::ssh: return "Review SSH settings";
        case Stage::reach: return "Edit host";
        case Stage::encryption: return "Review TLS settings";
        case Stage::signIn: return "Edit password";
        case Stage::database: return "Edit database name";
        }
        return "";
    }

    static ConnectionProbeFailure postgres(std::string details, ConnStatusType lastStatus, bool needsPassword) {
        details.erase(details.find_last_not_of(" \t\r\n") + 1);
        auto text = details;
        std::ranges::transform(text, text.begin(), [](unsigned char ch) { return std::tolower(ch); });
        auto mentions = [&](std::string_view token) { return text.find(token) != std::string::npos; };
        auto stage = Stage::reach;
        if (mentions("database \"") && (mentions("does not exist") || mentions("permission denied for database")))
            stage = Stage::database;
        else if (needsPassword || mentions("authentication failed") || mentions("pg_hba.conf") ||
                 mentions("role \"") || mentions("connection slots") || mentions("too many clients"))
            stage = Stage::signIn;
        else if (lastStatus == CONNECTION_SSL_STARTUP || lastStatus == CONNECTION_GSS_STARTUP ||
                 mentions("certificate") || mentions("ssl") || mentions("tls") || mentions("gssapi"))
            stage = Stage::encryption;
        else if (lastStatus == CONNECTION_AUTH_OK || lastStatus == CONNECTION_CHECK_WRITABLE || lastStatus == CONNECTION_CHECK_STANDBY)
            stage = Stage::database;
        return {stage, std::move(details)};
    }
};

class Database {
public:
    static constexpr int sqlPreviewLimit = 2'000;

private:
    using Connection = std::unique_ptr<PGconn, decltype(&PQfinish)>;
    using Response = std::unique_ptr<PGresult, decltype(&PQclear)>;
    Connection connection{nullptr, PQfinish};
    SQLCancellation* operationCancellation{};

    void command(const char* statement) {
        Response response(PQexec(connection.get(), statement), PQclear);
        if (!response || PQresultStatus(response.get()) != PGRES_COMMAND_OK)
            throw std::runtime_error(PQerrorMessage(connection.get()));
    }

    std::string identifier(const std::string& name) {
        std::unique_ptr<char, decltype(&PQfreemem)> escaped(
            PQescapeIdentifier(connection.get(), name.data(), name.size()), PQfreemem);
        if (!escaped) throw std::runtime_error(PQerrorMessage(connection.get()));
        return escaped.get();
    }

    static std::string sqlQuote(std::string_view value, char delimiter) {
        std::string result(1, delimiter);
        for (char ch : value) {
            result += ch;
            if (ch == delimiter) result += ch;
        }
        result += delimiter;
        return result;
    }

    Database(const std::string& uri, const std::string& password, bool write, bool restrictedSearchPath = true) {
        if (!uri.starts_with("postgresql://") && !uri.starts_with("postgres://"))
            throw std::runtime_error("Enter a PostgreSQL connection URL.");
        const char* keys[] = {"dbname", "connect_timeout", "client_encoding", "application_name", "password", "sslrootcert", nullptr};
        const char* values[] = {uri.c_str(), "8", "UTF8", "DB Cowboy", password.empty() ? nullptr : password.c_str(),
                                fallbackRootCertificate(uri), nullptr};
        connection.reset(PQconnectdbParams(keys, values, 1));
        if (!connection) throw std::runtime_error("Unable to allocate a connection.");
        if (PQstatus(connection.get()) != CONNECTION_OK)
            throw ConnectionProbeFailure::postgres(PQerrorMessage(connection.get()), PQstatus(connection.get()),
                                                    PQconnectionNeedsPassword(connection.get()) == 1);
        command(write ? "BEGIN READ WRITE" : "BEGIN READ ONLY");
        command("SET LOCAL statement_timeout = '30s'");
        command("SET LOCAL lock_timeout = '5s'");
        command("SET LOCAL standard_conforming_strings = on");
        if (write && restrictedSearchPath) command("SET LOCAL search_path = pg_catalog");
    }

    static constexpr auto rowEditAccessSQL = R"sql(
            WITH target AS (SELECT $1::pg_catalog.regclass AS oid),
                 access AS (
                    SELECT oid, NOT pg_catalog.pg_is_in_recovery() AND (
                        pg_catalog.has_table_privilege(oid, 'INSERT, UPDATE, DELETE, TRUNCATE')
                        OR CASE WHEN pg_catalog.current_setting('server_version_num')::integer >= 170000
                            THEN pg_catalog.has_table_privilege(oid, 'MAINTAIN') ELSE false END
                    ) AS can_lock
                    FROM target
                 ),
                 writable AS (
                    SELECT a.attnum, coalesce(a.attnum = ANY(i.indkey[0:i.indnkeyatts-1]), false) AS key
                    FROM access
                    JOIN pg_catalog.pg_attribute a ON a.attrelid = access.oid
                    LEFT JOIN pg_catalog.pg_index i ON i.indrelid = access.oid AND i.indisprimary
                    WHERE a.attnum > 0 AND NOT a.attisdropped AND a.attgenerated = '' AND a.attidentity <> 'a'
                 )
            SELECT (can_lock AND (pg_catalog.has_table_privilege(oid, 'INSERT') OR EXISTS (
                        SELECT FROM writable WHERE pg_catalog.has_column_privilege(oid, attnum, 'INSERT'))))::text,
                   (can_lock AND EXISTS (SELECT FROM writable
                        WHERE NOT key AND pg_catalog.has_column_privilege(oid, attnum, 'UPDATE')))::text,
                   (can_lock AND pg_catalog.has_table_privilege(oid, 'DELETE'))::text
            FROM access
        )sql";

    static constexpr auto rowColumns = R"sql(
            SELECT a.attname, (a.attgenerated = '' AND a.attidentity <> 'a')::text,
                   coalesce(a.attnum = ANY(i.indkey[0:i.indnkeyatts-1]), false)::text,
                   pg_catalog.format_type(a.atttypid, NULL),
                   pg_catalog.format_type(a.atttypid, a.atttypmod),
                   (NOT a.attnotnull)::text, (a.atthasdef OR a.attidentity <> '')::text,
                   pg_catalog.has_column_privilege(c.oid, a.attnum, 'INSERT')::text,
                   pg_catalog.has_column_privilege(c.oid, a.attnum, 'UPDATE')::text
            FROM pg_catalog.pg_class c
            JOIN pg_catalog.pg_attribute a ON a.attrelid = c.oid
            LEFT JOIN pg_catalog.pg_index i ON i.indrelid = c.oid AND i.indisprimary
            WHERE c.oid = $1::pg_catalog.regclass AND c.relkind IN ('r','p')
              AND a.attnum > 0 AND NOT a.attisdropped
            ORDER BY a.attnum
        )sql";

    void applyRow(const RowChange& change) {
        auto table = identifier(change.relation.schema) + "." + identifier(change.relation.name);
        auto lock = "LOCK TABLE " + table + " IN ROW EXCLUSIVE MODE";
        query(lock);
        if (!change.relation.objectId.empty()) {
            const auto identity = query("SELECT pg_catalog.to_regclass($1)::pg_catalog.oid::text", 1, {table});
            if (identity.rows.front().front() != change.relation.objectId)
                throw std::runtime_error(table + " was replaced after the batch was staged. Discard the staged changes and reload the table.");
        }
        auto metadata = query(rowColumns, 1600, {table});
        if (metadata.rows.empty()) throw std::runtime_error("Staged writes require a PostgreSQL table.");
        std::string predicate, fromOriginal;
        std::vector<std::string> parameters;
        if (change.kind != ChangeKind::insert) {
            if (std::ranges::none_of(metadata.rows, [](const auto& column) { return column[2] == "true"; }))
                throw std::runtime_error("Updating or deleting a row requires a primary key.");
            if (change.rowSnapshot) {
                std::map<std::string, std::optional<std::string>> before;
                for (const auto& value : *change.rowSnapshot) before.emplace(value.name, value.text);
                if (before.size() != metadata.rows.size())
                    throw std::runtime_error("The table changed since the row was loaded. Refresh it before retrying.");
                auto require = [&](const std::string& check) {
                    if (!predicate.empty()) predicate += " AND ";
                    predicate += check;
                };
                for (const auto& column : metadata.rows) {
                    const auto field = before.find(column[0]);
                    if (field == before.end())
                        throw std::runtime_error("The table changed since the row was loaded. Refresh it before retrying.");
                    const auto name = "t." + identifier(column[0]);
                    const auto json = "pg_catalog.to_jsonb(" + name + ")";
                    if (!field->second) {
                        require(json + " IS NULL");
                        continue;
                    }
                    parameters.push_back(*field->second);
                    require(json + " IS NOT NULL");
                    require("pg_catalog.format('%s', " + name + ") COLLATE pg_catalog.\"C\" = $" +
                        std::to_string(parameters.size()) + "::pg_catalog.text");
                    if (column[2] == "true") {
                        parameters.push_back(*field->second);
                        require(name + " = $" + std::to_string(parameters.size()) + "::" + column[3]);
                    }
                }
            } else {
                parameters.push_back(change.original);
                predicate = "pg_catalog.to_jsonb(t) = $1::pg_catalog.jsonb";
                fromOriginal = "pg_catalog.jsonb_populate_record(NULL::" + table + ", $1::pg_catalog.jsonb) AS original";
                for (const auto& column : metadata.rows) {
                    if (column[2] != "true") continue;
                    auto name = identifier(column[0]);
                    predicate += " AND t." + name + " = original." + name;
                }
            }
        }
        Result result;
        if (change.kind == ChangeKind::remove) {
            const auto usingOriginal = fromOriginal.empty() ? "" : " USING " + fromOriginal;
            result = query("DELETE FROM " + table + " AS t" + usingOriginal + " WHERE " + predicate, 1, parameters);
        } else {
            const bool insert = change.kind == ChangeKind::insert;
            std::vector<RowFieldValue> legacyFields;
            std::string patch;
            if (!change.textValues) {
                auto keys = query("SELECT pg_catalog.jsonb_object_keys($1::pg_catalog.jsonb)", 1600, {change.values});
                if (keys.truncated) throw std::runtime_error("Too many fields in the staged change.");
                for (const auto& row : keys.rows) legacyFields.push_back({row[0], std::nullopt});
                parameters.push_back(change.values);
                patch = "pg_catalog.jsonb_populate_record(NULL::" + table + ", $" +
                    std::to_string(parameters.size()) + "::pg_catalog.jsonb) AS patch";
            }
            const auto& fields = change.textValues ? *change.textValues : legacyFields;
            std::string columns, values, assignments;
            for (const auto& field : fields) {
                auto match = std::find_if(metadata.rows.begin(), metadata.rows.end(),
                    [&](const auto& column) { return column[0] == field.name; });
                if (match == metadata.rows.end() || (*match)[1] != "true" ||
                        (!insert && (*match)[2] == "true"))
                    throw std::runtime_error("Cannot write column " + field.name + ".");
                auto name = identifier(field.name);
                std::string value;
                if (!patch.empty()) value = "patch." + name;
                else if (!field.text) value = "NULL::" + (*match)[3];
                else {
                    parameters.push_back(*field.text);
                    value = "$" + std::to_string(parameters.size()) + "::" + (*match)[3];
                }
                if (!columns.empty()) { columns += ", "; values += ", "; assignments += ", "; }
                columns += name;
                values += value;
                assignments += name + " = " + value;
            }
            if (insert) {
                const auto input = patch.empty() ? "VALUES (" + values + ")" : "SELECT " + values + " FROM " + patch;
                result = columns.empty() ? query("INSERT INTO " + table + " DEFAULT VALUES") :
                    query("INSERT INTO " + table + " (" + columns + ") " + input, 1, parameters);
            } else {
                if (columns.empty()) throw std::runtime_error("Enter at least one changed field.");
                auto source = fromOriginal;
                if (!patch.empty()) source += source.empty() ? patch : ", " + patch;
                if (!source.empty()) source = " FROM " + source;
                result = query("UPDATE " + table + " AS t SET " + assignments + source + " WHERE " +
                    predicate, 1, parameters);
            }
        }
        if (result.affected != 1)
            throw std::runtime_error("A row changed or is no longer writable. The batch was rolled back.");
    }

    struct VectorSource {
        struct Link { std::string name, relation, join; };
        std::string relation, from, value, label, scope, order, rowKey, recordKey;
        bool unscoped;
        std::vector<std::string> primaryKey;
        std::optional<Link> linked;
        std::vector<std::pair<std::string, std::string>> labels;
        std::string labelChoice;
        std::string metadata;
    };

    std::string vectorKey(const std::vector<std::string>& columns) {
        if (columns.empty()) return "NULL::jsonb";
        std::string values, present;
        for (const auto& column : columns) {
            auto expression = "t." + identifier(column);
            values += (values.empty() ? "" : ", ") + expression;
            present += (present.empty() ? "" : " AND ") + expression + " IS NOT NULL";
        }
        return "CASE WHEN " + present + " THEN pg_catalog.jsonb_build_array(" + values + ") END";
    }

    VectorSource vectorSource(const VectorColumnInfo& column, const std::string& labelChoice = {}, bool collectLabels = false) {
        auto inventory = vectorInventory();
        auto live = std::find_if(inventory.begin(), inventory.end(), [&](const auto& item) {
            return item.schema == column.schema && item.table == column.table && item.column == column.column &&
                item.storage == column.storage && item.typeSchema == column.typeSchema && item.dimensions == column.dimensions;
        });
        if (live == inventory.end()) throw std::runtime_error("The vector column changed. Reopen Vector Lab to refresh it.");
        auto relation = identifier(column.schema) + "." + identifier(column.table);
        auto columns = query(R"sql(
            SELECT a.attname, coalesce(a.attnum = ANY(i.indkey[0:i.indnkeyatts-1]), false)::text, coalesce(i.indnkeyatts, 0),
                   (typ.typname NOT IN ('vector','halfvec','sparsevec','json','jsonb','bytea') AND typ.typcategory <> 'C')::text
            FROM pg_catalog.pg_attribute a
            JOIN pg_catalog.pg_type typ ON typ.oid = a.atttypid
            LEFT JOIN pg_catalog.pg_index i ON i.indrelid = a.attrelid AND i.indisprimary
            WHERE a.attrelid = $1::pg_catalog.regclass
              AND a.attnum > 0 AND NOT a.attisdropped
              AND pg_catalog.has_column_privilege(a.attrelid, a.attnum, 'SELECT')
            ORDER BY a.attnum
        )sql", 1600, {relation});
        auto has = [&](const std::string& name) {
            return std::any_of(columns.rows.begin(), columns.rows.end(), [&](const auto& col) { return col[0] == name; });
        };
        std::string label = "'Embedding'";
        for (auto name : {"word", "title", "name", "label", "sense_text", "content", "text", "id"}) {
            if (!has(name)) continue;
            label = "coalesce(pg_catalog.left(t." + identifier(name) + "::text, 160), 'Unlabeled')";
            break;
        }
        bool unscoped = true;
        std::string scope;
        for (auto name : {"model", "model_revision", "pipeline"}) {
            if (!scope.empty()) scope += ", ";
            if (has(name)) {
                scope += "t." + identifier(name) + "::text";
                unscoped = false;
            } else {
                scope += "NULL::text";
            }
        }
        std::vector<std::string> primary;
        for (const auto& field : columns.rows) {
            if (field[1] == "true") primary.push_back(field[0]);
        }
        if (!columns.rows.empty() && primary.size() != static_cast<size_t>(std::stoi(columns.rows.front()[2]))) primary.clear();
        auto records = primary;
        std::erase_if(records, [](const auto& name) { return name == "model" || name == "model_revision" || name == "pipeline"; });
        auto refs = query(R"sql(
            SELECT f.oid, n.nspname, c.relname, a.attname, b.attname, selected.attname,
                   pg_catalog.cardinality(f.conkey), pg_catalog.has_table_privilege(c.oid, 'SELECT')::text
            FROM pg_catalog.pg_constraint f
            JOIN pg_catalog.pg_class c ON c.oid = f.confrelid
            JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace
            CROSS JOIN LATERAL unnest(f.conkey, f.confkey) WITH ORDINALITY AS k(source, target, position)
            JOIN pg_catalog.pg_attribute a ON a.attrelid = f.conrelid AND a.attnum = k.source
            JOIN pg_catalog.pg_attribute b ON b.attrelid = c.oid AND b.attnum = k.target
            LEFT JOIN LATERAL (
                SELECT x.attname FROM pg_catalog.pg_attribute x
                WHERE x.attrelid = c.oid AND x.attnum > 0 AND NOT x.attisdropped
                  AND x.attname IN ('word','title','name','label')
                  AND pg_catalog.has_column_privilege(c.oid, x.attnum, 'SELECT')
                ORDER BY pg_catalog.array_position(ARRAY['word','title','name','label'], x.attname::text) LIMIT 1
            ) selected ON true
            WHERE f.conrelid = $1::pg_catalog.regclass AND f.contype = 'f' AND f.convalidated
              AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
              AND pg_catalog.has_column_privilege(f.conrelid, k.source, 'SELECT')
              AND pg_catalog.has_column_privilege(c.oid, k.target, 'SELECT')
            ORDER BY f.oid, k.position
        )sql", 1600, {relation});
        std::vector<std::vector<std::vector<std::string>>> foreignKeys;
        for (const auto& item : refs.rows) {
            if (foreignKeys.empty() || foreignKeys.back().front()[0] != item[0]) foreignKeys.emplace_back();
            foreignKeys.back().push_back(item);
        }
        std::erase_if(foreignKeys, [](const auto& key) { return key.size() != static_cast<size_t>(std::stoi(key.front()[6])); });
        auto context = std::find_if(foreignKeys.begin(), foreignKeys.end(), [](const auto& key) { return key.front()[5] != "NULL"; });
        if (context == foreignKeys.end() && foreignKeys.size() == 1) context = foreignKeys.begin();
        std::string from = relation + " t", order;
        std::optional<VectorSource::Link> coverageLink;
        std::vector<std::pair<std::string, std::string>> choices;
        for (const auto& row : columns.rows) if (row[3] == "true") choices.emplace_back("row:" + row[0], column.table + "." + row[0]);
        const auto hasChoice = [&] {
            return std::ranges::any_of(choices, [&](const auto& choice) { return choice.first == labelChoice; });
        };
        if (context != foreignKeys.end()) {
            records.clear();
            std::string join;
            for (const auto& pair : *context) {
                records.push_back(pair[3]);
                join += (join.empty() ? "" : " AND ") + std::string("t.") + identifier(pair[3]) + " = linked." + identifier(pair[4]);
            }
            const auto& linked = context->front();
            const auto target = identifier(linked[1]) + "." + identifier(linked[2]);
            if (linked[7] == "true") coverageLink = VectorSource::Link{linked[1] + "." + linked[2], target, join};
            if (collectLabels || labelChoice.starts_with("linked:")) {
                const auto fields = query(R"sql(
                    SELECT a.attname FROM pg_catalog.pg_attribute a
                    JOIN pg_catalog.pg_type typ ON typ.oid = a.atttypid
                    WHERE a.attrelid = $1::pg_catalog.regclass AND a.attnum > 0 AND NOT a.attisdropped
                      AND pg_catalog.has_column_privilege(a.attrelid, a.attnum, 'SELECT')
                      AND typ.typname NOT IN ('vector','halfvec','sparsevec','json','jsonb','bytea') AND typ.typcategory <> 'C'
                    ORDER BY a.attnum
                    )sql", 1600, {target});
                for (const auto& row : fields.rows) choices.emplace_back("linked:" + row[0], linked[2] + "." + row[0]);
            }
            if (linked[5] != "NULL" || ((collectLabels || labelChoice.starts_with("linked:")) &&
                std::ranges::any_of(choices, [](const auto& item) { return item.first.starts_with("linked:"); }))) {
                from += " LEFT JOIN " + target + " linked ON " + join;
            }
            if (linked[5] != "NULL") {
                label = "coalesce(pg_catalog.left(linked." + identifier(linked[5]) + "::text, 160), " + label + ")";
            }
        }
        std::string applied;
        if (hasChoice()) {
            applied = labelChoice;
            const auto alias = applied.starts_with("linked:") ? "linked." : "t.";
            label = "coalesce(pg_catalog.left(" + std::string(alias) + identifier(applied.substr(applied.find(':') + 1)) +
                "::text, 160), 'Unlabeled')";
        }
        for (const auto& name : primary) order += (order.empty() ? " ORDER BY t." : ", t.") + identifier(name);
        std::string metadata;
        if (collectLabels) {
            auto add = [&](const std::string& key) {
                const bool local = key.starts_with("row:");
                const auto field = std::string(local ? "t." : "linked.") + identifier(key.substr(local ? 4 : 7)) + "::text";
                if (!metadata.empty()) metadata += ", ";
                metadata += sqlQuote(key, '\'') + ", CASE WHEN pg_catalog.char_length(" + field +
                    ") > 1500 THEN pg_catalog.jsonb_build_array(pg_catalog.left(" + field + ", 1500)) ELSE pg_catalog.to_jsonb(" + field + ") END";
            };
            const std::set<std::string> preferred{"row:model", "row:model_revision", "row:pipeline"};
            size_t locals = 0, links = 0;
            for (const auto& [key, _] : choices) if (preferred.contains(key)) { add(key); ++locals; }
            for (const auto& [key, _] : choices) {
                if (key.starts_with("linked:") && links++ < 10) add(key);
                else if (key.starts_with("row:") && !preferred.contains(key) && locals++ < 20) add(key);
            }
        }
        return {relation, from, "t." + identifier(column.column), label, "pg_catalog.jsonb_build_array(" + scope + ")",
                order, vectorKey(primary), vectorKey(records), unscoped, std::move(primary), std::move(coverageLink),
                std::move(choices), std::move(applied), metadata.empty() ? "'{}'::text" : "pg_catalog.jsonb_build_object(" + metadata + ")::text"};
    }

public:
    static void apply(const std::string& uri, const std::string& password, const std::vector<RowChange>& changes,
                      SQLCancellation* cancellation = nullptr, const std::function<void()>& beforeCommit = {}) {
        if (cancellation) cancellation->checkpoint();
        Database db(uri, password, true);
        const auto applyRows = [&changes](Database& db) {
            for (const auto& change : changes) db.applyRow(change);
            return Result{};
        };
        if (cancellation) db.cancellableOperation(*cancellation, applyRows);
        else applyRows(db);
        if (beforeCommit) beforeCommit();
        db.commitChanges();
    }

    static std::vector<Result> writeBatch(const std::string& uri, const std::string& password,
                                          const std::vector<std::string>& statements,
                                          SQLCancellation* cancellation = nullptr) {
        Database db(uri, password, true, false);
        auto results = db.statementBatch(statements, true, cancellation);
        db.commitChanges();
        for (auto& result : results) result.committed = true;
        return results;
    }

    static bool cancel(SQLCancellation& run, const std::string& uri, const std::string& password) {
        return run.dispatch([&](const std::string& pid, const std::string& prefix) {
            Database db(uri, password);
            db.command("SET LOCAL statement_timeout = '2s'");
            for (int attempt = 0; attempt < 8; ++attempt) {
                auto response = db.query(R"sql(
                    SELECT pg_catalog.pg_cancel_backend(pid)
                    FROM pg_catalog.pg_stat_activity
                    WHERE pid = $1::integer AND datname = pg_catalog.current_database()
                      AND state = 'active' AND pg_catalog.starts_with(query, $2)
                )sql", 1, {pid, prefix});
                if (!response.rows.empty()) return response.rows.front().front() == "t";
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
                db.query("SELECT pg_catalog.pg_stat_clear_snapshot()");
            }
            return false;
        });
    }

private:
    void commitChanges() {
        try {
            command("COMMIT");
        } catch (const std::runtime_error& error) {
            if (PQstatus(connection.get()) != CONNECTION_OK)
                throw std::runtime_error("Commit outcome unknown. Refresh the affected tables before retrying.");
            throw;
        }
    }

public:

private:
    using AddressOptions = std::unique_ptr<PQconninfoOption, decltype(&PQconninfoFree)>;

    static AddressOptions parseAddress(const std::string& uri, bool allowKeywords = false) {
        if (uri.find('\0') != std::string::npos ||
            (!allowKeywords && !uri.starts_with("postgresql://") && !uri.starts_with("postgres://")))
            throw std::runtime_error("Enter a PostgreSQL connection URL.");
        AddressOptions options(PQconninfoParse(uri.c_str(), nullptr), PQconninfoFree);
        if (!options) throw std::runtime_error("The PostgreSQL connection URL is invalid.");
        return options;
    }

    static const char* fallbackRootCertificate(const std::string& uri) {
        const auto environmentRoot = g_getenv("PGSSLROOTCERT"), environmentService = g_getenv("PGSERVICE");
        if ((environmentRoot && *environmentRoot) || (environmentService && *environmentService)) return nullptr;
        const auto options = parseAddress(uri);
        bool verifyHost = false;
        for (auto option = options.get(); option->keyword; ++option) {
            if (!option->val || !*option->val) continue;
            const std::string_view key(option->keyword);
            if (key == "sslrootcert" || key == "service") return nullptr;
            if (key == "sslmode") verifyHost = std::string_view(option->val) == "verify-full";
        }
        if (!verifyHost) return nullptr;
        const auto home = g_getenv("HOME");
        const auto userRoot = std::string(home && *home ? home : g_get_home_dir()) + "/.postgresql/root.crt";
        if (g_file_test(userRoot.c_str(), G_FILE_TEST_EXISTS)) return nullptr;
        return systemCABundle();
    }

    static std::string defaultTLS(const std::string& host, bool hasCertificates) {
        const auto local = host.empty() || host.starts_with('/') || g_ascii_strcasecmp(host.c_str(), "localhost") == 0 ||
            host == "127.0.0.1" || host == "::1" || host == "[::1]";
        return !hasCertificates && local ? "disable" : "verify-full";
    }

    static std::string encodedAddress(const std::map<std::string, std::string>& values) {
        std::string uri = "postgresql:///?";
        bool first = true;
        for (const auto& [key, value] : values) {
            if (value.empty()) continue;
            if (value.find('\0') != std::string::npos) throw std::runtime_error("The connection fields contain invalid text.");
            std::unique_ptr<char, decltype(&g_free)> encoded(g_uri_escape_string(value.c_str(), nullptr, false), g_free);
            if (!first) uri += '&';
            uri += key + "=" + encoded.get();
            first = false;
        }
        return uri;
    }

    static std::optional<std::map<std::string, std::string>> npgsqlOptions(std::string_view text) {
        static const std::map<std::string, std::string> aliases{
            {"host", "host"}, {"server", "host"}, {"port", "port"}, {"database", "dbname"}, {"user", "user"},
            {"username", "user"}, {"userid", "user"}, {"password", "password"}, {"sslmode", "sslmode"},
            {"rootcertificate", "sslrootcert"}, {"sslcertificate", "sslcert"}, {"sslkey", "sslkey"}};
        std::map<std::string, std::string> values;
        size_t cursor = 0;
        auto skipSpace = [&] {
            while (cursor < text.size() && g_ascii_isspace(text[cursor])) ++cursor;
        };
        while (cursor < text.size()) {
            skipSpace();
            if (cursor == text.size()) break;
            if (text[cursor] == ';') { ++cursor; continue; }
            auto start = cursor;
            while (cursor < text.size() && text[cursor] != '=' && text[cursor] != ';') ++cursor;
            if (cursor == text.size() || text[cursor] != '=' || cursor == start) return {};
            auto key = std::string(text.substr(start, cursor - start));
            std::erase_if(key, [](char ch) { return g_ascii_isspace(ch) != 0; });
            for (auto& ch : key) ch = g_ascii_tolower(ch);
            ++cursor;
            skipSpace();
            std::string value;
            if (cursor < text.size() && (text[cursor] == '\'' || text[cursor] == '"')) {
                const auto quote = text[cursor++];
                bool closed = false;
                while (cursor < text.size()) {
                    const auto character = text[cursor++];
                    if (character == quote) {
                        if (cursor == text.size() || text[cursor] != quote) { closed = true; break; }
                        ++cursor;
                    }
                    value += character;
                }
                if (!closed) return {};
                skipSpace();
                if (cursor != text.size() && text[cursor] != ';') return {};
            } else {
                start = cursor;
                while (cursor < text.size() && text[cursor] != ';') ++cursor;
                value = SQLLanguage::trim(text.substr(start, cursor - start));
                const auto name = aliases.find(key);
                if (name != aliases.end() && name->second != "password" && value.find('=') != std::string::npos)
                    return {};
            }
            if (auto name = aliases.find(key); name != aliases.end()) {
                if (name->second == "sslmode") {
                    for (auto& ch : value) ch = g_ascii_tolower(ch);
                    if (value == "verifyca") value = "verify-ca";
                    if (value == "verifyfull") value = "verify-full";
                }
                values[name->second] = std::move(value);
            }
        }
        if (values.empty()) return {};
        return values;
    }

    static bool hasUnquotedSemicolon(std::string_view text) {
        char quote = 0;
        bool escaped = false;
        for (char ch : text) {
            if (escaped) { escaped = false; continue; }
            if (ch == '\\') { escaped = true; continue; }
            if (quote) {
                if (ch == quote) quote = 0;
            } else if (ch == '\'' || ch == '"') {
                quote = ch;
            } else if (ch == ';') {
                return true;
            }
        }
        return false;
    }

public:
    struct TunnelTarget { std::string hostname, destination; int port; };
    struct ConnectionFields {
        std::string host = "localhost", port = "5432", database = "postgres", user, sslMode;
        std::string rootCertificate, clientCertificate, clientKey;
    };
    static constexpr std::array sslModes{"", "disable", "allow", "prefer", "require", "verify-ca", "verify-full"};

    static ConnectionFields connectionFields(const std::string& address) {
        const auto options = parseAddress(address);
        auto value = [&](std::string_view key) -> std::string {
            for (auto option = options.get(); option->keyword; ++option)
                if (option->val && key == option->keyword) return option->val;
            return {};
        };
        return {value("host"), value("port"), value("dbname"), value("user"), value("sslmode"),
            value("sslrootcert"), value("sslcert"), value("sslkey")};
    }

    static std::string connectionAddress(const ConnectionFields& form, const std::optional<std::string>& original) {
        auto host = SQLLanguage::trim(form.host), port = SQLLanguage::trim(form.port);
        auto tls = SQLLanguage::trim(form.sslMode);
        for (size_t start = 0; start <= port.size();) {
            const auto end = port.find(',', start);
            const auto value = port.substr(start, end == std::string::npos ? end : end - start);
            if (!value.empty()) {
                const auto significant = value.find_first_not_of('0');
                if (significant == std::string::npos || value.size() - significant > 5 ||
                    value.find_first_not_of("0123456789") != std::string::npos || std::stoi(value.substr(significant)) > 65535)
                    throw std::runtime_error("Enter a PostgreSQL port from 1 to 65535.");
            }
            if (end == std::string::npos) break;
            start = end + 1;
        }
        if (std::ranges::find(sslModes, tls) == sslModes.end()) throw std::runtime_error("Choose a PostgreSQL TLS mode.");
        std::map<std::string, std::string> values;
        if (original) {
            const auto options = parseAddress(*original);
            for (auto part = options.get(); part->keyword; ++part)
                if (part->val && *part->val) values[part->keyword] = part->val;
        }
        if (host != values["host"]) values.erase("hostaddr");
        const auto hasCertificates = !form.rootCertificate.empty() || !form.clientCertificate.empty() || !form.clientKey.empty();
        if (tls.empty() && (!original || hasCertificates)) tls = defaultTLS(host, hasCertificates);
        if (form.rootCertificate == "system" && tls != "verify-full")
            throw std::runtime_error("System CA roots require verify-full TLS.");
        values["host"] = host;
        values["port"] = port;
        values["dbname"] = form.database;
        values["user"] = form.user;
        values["sslmode"] = tls;
        values["sslrootcert"] = form.rootCertificate;
        values["sslcert"] = form.clientCertificate;
        values["sslkey"] = form.clientKey;
        return savedAddress(encodedAddress(values));
    }

    struct ConnectionImport { std::string address, password; };

    static ConnectionImport importConnection(const std::string& source) {
        auto text = SQLLanguage::trim(source);
        if (text.empty() || text.find('\0') != std::string::npos)
            throw std::runtime_error("Paste a PostgreSQL connection string.");
        const auto scheme = SQLLanguage::upper(text.substr(0, 13));
        const bool uri = scheme.starts_with("POSTGRESQL://") || scheme.starts_with("POSTGRES://");
        if (uri) {
            const auto colon = text.find(':');
            for (size_t index = 0; index < colon; ++index) text[index] = g_ascii_tolower(text[index]);
        }
        std::map<std::string, std::string> values;
        auto parsed = !uri && text.find(';') != std::string::npos ? npgsqlOptions(text) : std::nullopt;
        if (!parsed) {
            if (!uri && hasUnquotedSemicolon(text))
                throw std::runtime_error("The PostgreSQL connection string is invalid.");
            try {
                auto options = parseAddress(text, !uri);
                for (auto part = options.get(); part->keyword; ++part)
                    if (part->val && *part->val) values[part->keyword] = part->val;
            } catch (const std::runtime_error&) {
                if (!uri) parsed = npgsqlOptions(text);
                if (!parsed) throw std::runtime_error("The PostgreSQL connection string is invalid.");
            }
        }
        if (parsed) values = std::move(*parsed);
        if (!uri && values["host"].empty() && values["hostaddr"].empty() && values["dbname"].empty())
            throw std::runtime_error("The connection string needs a host or database name.");
        auto secret = values.extract("password");
        if (values["sslmode"].empty()) {
            const auto hasCertificates = !values["sslrootcert"].empty() || !values["sslcert"].empty() || !values["sslkey"].empty();
            values["sslmode"] = defaultTLS(values["host"].empty() ? values["hostaddr"] : values["host"], hasCertificates);
        }
        const auto base = savedAddress(encodedAddress(values));
        return {connectionAddress(connectionFields(base), base), secret.empty() ? "" : std::move(secret.mapped())};
    }

    static std::string profileEndpoint(const std::string& uri) {
        try {
            const auto options = parseAddress(uri);
            auto value = [&](std::string_view key) -> std::string {
                for (auto option = options.get(); option->keyword; ++option)
                    if (option->val && key == option->keyword) return option->val;
                return {};
            };
            auto host = value("host");
            if (host.empty()) host = value("hostaddr");
            if (host.empty()) host = "Local socket";
            auto port = value("port"), database = value("dbname"), user = value("user");
            return (user.empty() ? "" : user + " @ ") + host + (port.empty() ? "" : " : " + port) +
                (database.empty() ? "" : " / " + database);
        } catch (const std::runtime_error&) {
            return "Saved PostgreSQL profile";
        }
    }

    static TunnelTarget tunnelTarget(const std::string& uri) {
        auto options = parseAddress(uri);
        std::string hostname, address, port;
        for (auto option = options.get(); option->keyword; ++option) {
            if (!option->val) continue;
            const auto name = std::string_view(option->keyword);
            if (name == "host") hostname = option->val;
            if (name == "hostaddr") address = option->val;
            if (name == "port") port = option->val;
        }
        if (hostname.empty()) hostname = address;
        auto valid = [](const std::string& host) {
            return !host.empty() && host.front() != '-' && host.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._:-%") == std::string::npos;
        };
        if (!valid(hostname) || (!address.empty() && !valid(address)) ||
            (!port.empty() && (port.size() > 5 || port.find_first_not_of("0123456789") != std::string::npos)))
            throw std::runtime_error("Enter a PostgreSQL URL with one TCP host and port for SSH forwarding.");
        const int number = port.empty() ? 5432 : std::stoi(port);
        if (number < 1 || number > 65535) throw std::runtime_error("Enter a valid PostgreSQL port.");
        return {hostname, address.empty() ? hostname : address, number};
    }

    static std::string tunneledAddress(const std::string& uri, int port) {
        const auto target = tunnelTarget(uri);
        auto options = parseAddress(uri);
        std::unique_ptr<char, decltype(&g_free)> host(g_uri_escape_string(target.hostname.c_str(), nullptr, false), g_free);
        std::string result = "postgresql:///?host=" + std::string(host.get()) + "&hostaddr=127.0.0.1&port=" + std::to_string(port);
        for (auto option = options.get(); option->keyword; ++option) {
            const auto name = std::string_view(option->keyword);
            if (!option->val || name == "host" || name == "hostaddr" || name == "port") continue;
            std::unique_ptr<char, decltype(&g_free)> value(g_uri_escape_string(option->val, nullptr, false), g_free);
            result += '&' + std::string(name) + '=' + value.get();
        }
        return result;
    }

    static std::string urlPassword(const std::string& uri) {
        auto options = parseAddress(uri);
        for (auto option = options.get(); option->keyword; ++option)
            if (std::string_view(option->keyword) == "password" && option->val) return option->val;
        return {};
    }

    static std::string savedAddress(const std::string& uri) {
        auto options = parseAddress(uri);
        const std::vector<std::string_view> allowed = {"host", "hostaddr", "port", "dbname", "user",
            "sslmode", "sslrootcert", "sslcert", "sslkey", "sslcrl", "sslcrldir",
            "sslnegotiation", "sslcertmode", "sslcompression", "ssl_min_protocol_version", "ssl_max_protocol_version",
            "gssencmode", "gsslib", "gssdelegation", "krbsrvname", "channel_binding", "target_session_attrs",
            "load_balance_hosts", "require_auth"};
        const std::vector<std::string_view> ignored = {"password", "passfile", "sslpassword", "connect_timeout",
            "client_encoding", "application_name", "fallback_application_name"};
        std::string result = "postgresql:///?";
        bool first = true;
        for (auto option = options.get(); option->keyword; ++option) {
            auto name = std::string_view(option->keyword);
            if (!option->val || !*option->val || std::find(ignored.begin(), ignored.end(), name) != ignored.end()) continue;
            if (std::find(allowed.begin(), allowed.end(), name) == allowed.end())
                throw std::runtime_error("Saved profiles do not support the " + std::string(name) + " URL option.");
            std::unique_ptr<char, decltype(&g_free)> value(g_uri_escape_string(option->val, nullptr, false), g_free);
            if (!first) result += '&';
            result += std::string(option->keyword) + '=' + value.get();
            first = false;
        }
        return result;
    }

    explicit Database(const std::string& uri, const std::string& password = "") : Database(uri, password, false) {}

    Result cancellableOperation(SQLCancellation& cancellation, auto action) {
        struct Finish {
            SQLCancellation*& current;
            SQLCancellation& token;
            ~Finish() { token.finish(); current = nullptr; }
        } finish{operationCancellation, cancellation};
        cancellation.checkpoint(std::to_string(PQbackendPID(connection.get())));
        operationCancellation = &cancellation;
        Result result;
        try {
            result = action(*this);
        } catch (...) {
            cancellation.checkpoint({}, true);
            throw;
        }
        cancellation.checkpoint({}, true);
        return result;
    }

    static std::string probeConnection(const std::string& uri, const std::string& password, auto cancelled) {
        const char* keys[] = {"dbname", "client_encoding", "application_name", "password", "sslrootcert", nullptr};
        const char* values[] = {uri.c_str(), "UTF8", "DB Cowboy", password.empty() ? nullptr : password.c_str(),
                                fallbackRootCertificate(uri), nullptr};
        if (cancelled()) throw std::runtime_error("Connection test cancelled.");
        Connection probe(PQconnectStartParams(keys, values, 1), PQfinish);
        if (!probe) throw std::runtime_error("Unable to allocate a connection.");
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        auto lastStatus = PQstatus(probe.get());
        auto failure = [&](const char* details) {
            return ConnectionProbeFailure::postgres(details, lastStatus, PQconnectionNeedsPassword(probe.get()) == 1);
        };
        auto state = lastStatus == CONNECTION_BAD ? PGRES_POLLING_FAILED : PGRES_POLLING_WRITING;
        for (;;) {
            if (cancelled()) throw std::runtime_error("Connection test cancelled.");
            if (state == PGRES_POLLING_FAILED) throw failure(PQerrorMessage(probe.get()));
            if (state == PGRES_POLLING_OK) break;
            if (std::chrono::steady_clock::now() >= deadline)
                throw failure("PostgreSQL did not finish connecting within eight seconds.");
            pollfd socket{PQsocket(probe.get()), static_cast<short>(state == PGRES_POLLING_READING ? POLLIN : POLLOUT), 0};
            if (socket.fd < 0) throw failure(PQerrorMessage(probe.get()));
            const auto ready = poll(&socket, 1, 100);
            if (ready < 0 && errno != EINTR) throw std::runtime_error("Could not wait for the PostgreSQL socket.");
            if (ready > 0) {
                state = PQconnectPoll(probe.get());
                if (state != PGRES_POLLING_FAILED) lastStatus = PQstatus(probe.get());
            }
        }
        const auto version = PQparameterStatus(probe.get(), "server_version");
        return "Connected as " + std::string(PQuser(probe.get())) + " · PostgreSQL " + (version ? version : "version unavailable") +
            " · TLS " + (PQsslInUse(probe.get()) ? "on" : "off");
    }

    Result query(const std::string& sql, int limit = 200, const std::vector<std::string>& parameters = {}, bool drain = false) {
        if (operationCancellation) operationCancellation->checkpoint();
        const auto tagged = operationCancellation ? operationCancellation->prefix + sql : std::string{};
        const auto& statement = operationCancellation ? tagged : sql;
        std::vector<const char*> values;
        for (const auto& value : parameters) {
            if (value.find('\0') != std::string::npos) throw std::runtime_error("Invalid parameter.");
            values.push_back(value.c_str());
        }
        if (!PQsendQueryParams(connection.get(), statement.c_str(), static_cast<int>(values.size()),
                nullptr, values.data(), nullptr, nullptr, 0)
            || !PQsetSingleRowMode(connection.get()))
            throw std::runtime_error(PQerrorMessage(connection.get()));

        Result result;
        result.connectionLabel = std::string(PQdb(connection.get())) + " @ " + PQhost(connection.get());
        if (const char* version = PQparameterStatus(connection.get(), "server_version")) result.serverVersion = version;
        while (auto raw = PQgetResult(connection.get())) {
            Response response(raw, PQclear);
            switch (PQresultStatus(raw)) {
                case PGRES_COMMAND_OK:
                    if (const char* count = PQcmdTuples(raw); *count) result.affected = std::stoll(count);
                    continue;
                case PGRES_TUPLES_OK:
                case PGRES_SINGLE_TUPLE: {
                    std::string_view tag = PQcmdStatus(raw);
                    if (tag.starts_with("INSERT ") || tag.starts_with("UPDATE ") ||
                        tag.starts_with("DELETE ") || tag.starts_with("MERGE ")) {
                        if (const char* count = PQcmdTuples(raw); *count) result.affected = std::stoll(count);
                    }
                    if (result.columns.empty())
                        for (int i = 0; i < PQnfields(raw); ++i) {
                            result.columns.emplace_back(PQfname(raw, i));
                            result.columnTypes.emplace_back(builtinTypeName(PQftype(raw, i)));
                        }
                    if (PQntuples(raw) == 0) continue;
                    if (result.rows.size() == static_cast<size_t>(limit)) {
                        result.truncated = true;
                        if (drain) continue;
                        return result;
                    }
                    result.rows.emplace_back();
                    result.nullColumns.emplace_back();
                    for (int i = 0; i < PQnfields(raw); ++i) {
                        const bool empty = PQgetisnull(raw, 0, i);
                        result.rows.back().emplace_back(empty ? "NULL" : PQgetvalue(raw, 0, i));
                        result.nullColumns.back().push_back(empty);
                    }
                    break;
                }
                default: {
                    const auto position = PQresultErrorField(raw, PG_DIAG_STATEMENT_POSITION);
                    PostgresStatementError error(PQresultErrorMessage(raw), position ? std::atoi(position) : 0);
                    // The statement has already ended; collect the trailing results so the connection can take
                    // the next command instead of reporting "another command is already in progress".
                    response.reset();
                    while (auto rest = PQgetResult(connection.get())) PQclear(rest);
                    throw error;
                }
            }
        }
        return result;
    }

    std::vector<Result> readBatch(const std::vector<std::string>& statements,
                                  SQLCancellation* cancellation = nullptr, bool stopAtPreview = false) {
        return statementBatch(statements, false, cancellation, stopAtPreview && statements.size() == 1);
    }

private:
    std::vector<Result> statementBatch(const std::vector<std::string>& statements, bool write,
                                       SQLCancellation* cancellation = nullptr, bool stopAtPreview = false) {
        if (statements.empty() || std::any_of(statements.begin(), statements.end(), SQLLanguage::closesTransaction))
            throw std::runtime_error("Run SQL within the transaction managed by DB Cowboy.");
        struct Finish {
            SQLCancellation* token;
            ~Finish() { if (token) token->finish(); }
        } finish{cancellation};
        if (cancellation) {
            cancellation->checkpoint();
            cancellation->checkpoint(query("SELECT pg_catalog.pg_backend_pid()", 1).rows.front().front());
        }
        std::vector<Result> results;
        for (size_t index = 0; index < statements.size(); ++index) {
            const auto& statement = statements[index];
            command("SET LOCAL statement_timeout = '30s'");
            command("SET LOCAL standard_conforming_strings = on");
            if (cancellation) cancellation->checkpoint();
            Result result;
            try {
                result = query((cancellation ? cancellation->prefix : "") + statement, sqlPreviewLimit, {}, !stopAtPreview);
            } catch (PostgresStatementError& error) {
                if (cancellation) cancellation->checkpoint();
                if (error.position > 0) {
                    if (cancellation) error.position -= static_cast<int>(cancellation->prefix.size());
                    error.statement = index;
                }
                throw;
            } catch (...) {
                if (cancellation) cancellation->checkpoint();
                throw;
            }
            if (cancellation) cancellation->checkpoint();
            if (stopAtPreview && result.truncated) return {std::move(result)};
            if (PQtransactionStatus(connection.get()) != PQTRANS_INTRANS ||
                    query("SHOW transaction_read_only").rows != std::vector<std::vector<std::string>>{{write ? "off" : "on"}})
                throw std::runtime_error("A statement changed the transaction mode. Remaining statements were not run.");
            results.push_back(std::move(result));
        }
        if (cancellation) cancellation->checkpoint({}, true);
        return results;
    }

public:
    static constexpr auto catalogue = R"sql(
        SELECT n.nspname, c.relname, c.relkind,
               EXISTS (SELECT 1 FROM pg_catalog.pg_index i WHERE i.indrelid = c.oid AND i.indisprimary)::text, c.oid::text
        FROM pg_catalog.pg_class c
        JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace
        WHERE c.relkind IN ('r','p','v','m','f')
          AND n.nspname NOT IN ('pg_catalog', 'information_schema')
          AND left(n.nspname, 3) <> 'pg_'
          AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
          AND (pg_catalog.has_table_privilege(c.oid, 'SELECT') OR pg_catalog.has_any_column_privilege(c.oid, 'SELECT'))
        ORDER BY 1, 2
    )sql";

    static Relation catalogueRelation(const std::vector<std::string>& row) {
        return {row[0], row[1], row[2], row[3] == "true", row[4]};
    }

    Result visibleRelation(const RelationBookmark& bookmark) {
        return query(std::string("SELECT * FROM (") + catalogue +
            ") AS visible WHERE nspname = $1 AND relname = $2", 1, {bookmark.schema, bookmark.name});
    }

    Result refreshCatalogue(const std::vector<Relation>& keeping, int limit = 2000) {
        command("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ");
        auto result = query(std::string(catalogue) + " LIMIT $1", limit, {std::to_string(limit + 1)}, true);
        if (result.truncated) {
            for (const auto& target : keeping) {
                if (std::ranges::any_of(result.rows, [&](const auto& row) { return row[0] == target.schema && row[1] == target.name; })) continue;
                auto lookup = visibleRelation({target.schema, target.name});
                if (!lookup.rows.empty()) {
                    result.rows.push_back(std::move(lookup.rows.front()));
                    result.nullColumns.push_back(std::move(lookup.nullColumns.front()));
                }
            }
        }
        return result;
    }

    std::vector<std::string> installedExtensionNames() {
        auto result = query("SELECT extname FROM pg_catalog.pg_extension ORDER BY extname", std::numeric_limits<int>::max());
        std::vector<std::string> names;
        names.reserve(result.rows.size());
        for (auto& row : result.rows) names.push_back(std::move(row.front()));
        return names;
    }

    Result workspaceCatalogue(std::vector<std::string>& installed, const std::vector<Relation>& keeping = {}) {
        auto catalogue = refreshCatalogue(keeping);
        try { installed = installedExtensionNames(); }
        catch (const std::runtime_error&) { installed.clear(); }
        return catalogue;
    }

    std::vector<RowEditorColumn> editableColumns(const Relation& relation, bool insert) {
        const auto table = identifier(relation.schema) + "." + identifier(relation.name);
        auto metadata = query(rowColumns, 1600, {table});
        if (metadata.rows.empty()) throw std::runtime_error("The table has no visible columns.");
        std::vector<RowEditorColumn> fields;
        for (const auto& column : metadata.rows) {
            if (column[1] == "true" && (insert || column[2] == "false") && column[insert ? 7 : 8] == "true")
                fields.push_back({column[0], column[4], column[5] == "true", column[6] == "true"});
        }
        return fields;
    }

    Result completions(const std::string& prefix, const std::string& qualifier = {}) {
        return query(R"sql(
            WITH objects AS (
                SELECT c.oid, n.nspname, c.relname
                FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace
                WHERE c.relkind IN ('r','p','v','m','f') AND left(n.nspname, 3) <> 'pg_'
                  AND n.nspname <> 'information_schema' AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
            ), candidates AS (
                SELECT nspname || '.' || relname AS label,
                       pg_catalog.format('%I.%I', nspname, relname) AS insertion,
                       'Relation' AS kind, relname::text AS name, 0 AS priority,
                       nspname::text AS qualifier, pg_catalog.quote_ident(relname) AS member
                FROM objects WHERE pg_catalog.has_table_privilege(oid, 'SELECT')
                UNION ALL
                SELECT nspname || '.' || relname || '.' || a.attname, pg_catalog.quote_ident(a.attname),
                       'Column', a.attname::text, 1, relname::text, pg_catalog.quote_ident(a.attname)
                FROM objects JOIN pg_catalog.pg_attribute a ON a.attrelid = objects.oid
                WHERE a.attnum > 0 AND NOT a.attisdropped
                  AND pg_catalog.has_column_privilege(objects.oid, a.attnum, 'SELECT')
            )
            SELECT label, CASE WHEN $2 = '' THEN insertion ELSE member END, kind FROM candidates
            WHERE ($2 = '' AND pg_catalog.starts_with(pg_catalog.lower(label), pg_catalog.lower($1)))
               OR (pg_catalog.starts_with(pg_catalog.lower(name), pg_catalog.lower($1))
                   AND ($2 = '' OR qualifier = $2 OR (kind = 'Column'
                       AND NOT EXISTS (SELECT FROM candidates AS scoped WHERE scoped.qualifier = $2))))
            ORDER BY priority, label LIMIT 30
        )sql", 30, {prefix, qualifier});
    }

private:
    std::string installedExtensionSchema(const std::string& name, const std::string& relation = "") {
        auto result = query(R"sql(
            SELECT n.nspname FROM pg_catalog.pg_extension e
            LEFT JOIN pg_catalog.pg_depend d ON $2 <> '' AND d.refclassid = 'pg_catalog.pg_extension'::pg_catalog.regclass
                 AND d.refobjid = e.oid AND d.classid = 'pg_catalog.pg_class'::pg_catalog.regclass AND d.deptype = 'e'
            LEFT JOIN pg_catalog.pg_class c ON c.oid = d.objid AND c.relname = $2
            JOIN pg_catalog.pg_namespace n ON n.oid = CASE WHEN $2 = '' THEN e.extnamespace ELSE c.relnamespace END
            WHERE e.extname = $1
        )sql", 1, {name, relation});
        if (result.rows.empty()) throw std::runtime_error(name + " or its requested view is unavailable in this database.");
        return identifier(result.rows.front().front());
    }

public:
    Result extensionInsight(const std::string& name, size_t section, const std::string& first = "",
                            const std::string& second = "") {
        auto page = ExtensionInsight::page(name);
        if (!page || section >= page->sections.size()) throw std::runtime_error("Choose an available extension view.");
        auto schema = installedExtensionSchema(name, name == "citus" && section == 1 ? "citus_tables" : "");
        command("SET LOCAL search_path = pg_catalog");
        auto sql = page->sections[section].sql;
        for (size_t pos = 0; (pos = sql.find("@ext@", pos)) != std::string::npos; pos += schema.size())
            sql.replace(pos, 5, schema);
        if (name == "pg_trgm") return query(sql, 1, {first, second});
        if (sql.find("$1") != std::string::npos) return query(sql, 200, {name});
        return query(sql);
    }

    std::optional<Result> refreshExtensionInsight(const std::string& name, size_t section, const std::string& first,
                                                  const std::string& second, std::optional<std::vector<std::string>>& installed) {
        command("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ");
        installed = installedExtensionNames();
        if (std::ranges::find(*installed, name) == installed->end()) return std::nullopt;
        return extensionInsight(name, section, first, second);
    }

    Result spatialSample(const std::vector<std::string>& layer) {
        if (layer.size() != 6) throw std::runtime_error("Choose a readable PostGIS column.");
        auto schema = installedExtensionSchema("postgis");
        command("SET LOCAL search_path = pg_catalog");
        auto table = identifier(layer[0]) + "." + identifier(layer[1]);
        auto column = identifier(layer[2]);
        return query("WITH sample AS MATERIALIZED (SELECT " + schema + ".ST_Centroid(" + column + "::" +
            schema + ".geometry) AS point FROM " + table + " WHERE " + column + " IS NOT NULL LIMIT 1000) SELECT " +
            schema + ".ST_X(point) AS x, " + schema + ".ST_Y(point) AS y FROM sample WHERE NOT " +
            schema + ".ST_IsEmpty(point)", 1000);
    }

    ExtensionFootprint extensionFootprint(const std::string& extension) {
        const auto source = query(R"SQL(
WITH installed AS (
    SELECT oid FROM pg_catalog.pg_extension WHERE extname = $1
), members AS (
    SELECT d.classid, d.objid FROM pg_catalog.pg_depend d
    JOIN installed e ON e.oid = d.refobjid
    WHERE d.refclassid = 'pg_catalog.pg_extension'::pg_catalog.regclass AND d.deptype = 'e'
), counts AS (
    SELECT pg_catalog.unnest(ARRAY['Functions', 'Types', 'Operators', 'Index methods', 'Relations']) AS name,
           pg_catalog.unnest(ARRAY[
               count(*) FILTER (WHERE classid = 'pg_catalog.pg_proc'::pg_catalog.regclass),
               count(*) FILTER (WHERE classid = 'pg_catalog.pg_type'::pg_catalog.regclass),
               count(*) FILTER (WHERE classid = 'pg_catalog.pg_operator'::pg_catalog.regclass),
               count(*) FILTER (WHERE classid = 'pg_catalog.pg_am'::pg_catalog.regclass),
               count(*) FILTER (WHERE classid = 'pg_catalog.pg_class'::pg_catalog.regclass)
           ])::text AS detail
    FROM members
), columns AS (
    SELECT pg_catalog.format('%I.%I', n.nspname, c.relname) AS relation, a.attname::text AS name,
           pg_catalog.format_type(a.atttypid, a.atttypmod) AS detail
    FROM pg_catalog.pg_attribute a
    JOIN pg_catalog.pg_class c ON c.oid = a.attrelid
    JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace
    JOIN pg_catalog.pg_type t ON t.oid = a.atttypid
    LEFT JOIN pg_catalog.pg_type elem ON t.typcategory = 'A' AND elem.oid = t.typelem
    JOIN members m ON m.classid = 'pg_catalog.pg_type'::pg_catalog.regclass AND m.objid = coalesce(elem.oid, t.oid)
    WHERE a.attnum > 0 AND NOT a.attisdropped AND c.relkind IN ('r', 'p', 'm')
      AND n.nspname NOT IN ('pg_catalog', 'information_schema')
      AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
      AND pg_catalog.has_column_privilege(c.oid, a.attnum, 'SELECT')
    ORDER BY 1, 2 LIMIT 201
), indexes AS (
    SELECT pg_catalog.format('%I.%I', n.nspname, t.relname) AS relation, i.relname::text AS name,
           am.amname::text AS detail, pg_catalog.pg_relation_size(i.oid) AS size_bytes,
           (SELECT pg_catalog.string_agg(pg_catalog.format('%I.%I', ns.nspname, op.opcname), ', ' ORDER BY k.ordinality)
            FROM pg_catalog.unnest(x.indclass::oid[]) WITH ORDINALITY k(oid, ordinality)
            JOIN pg_catalog.pg_opclass op ON op.oid = k.oid
            JOIN pg_catalog.pg_namespace ns ON ns.oid = op.opcnamespace) AS operator_classes,
           coalesce(pg_catalog.array_to_string(i.reloptions, ', '), 'Default') AS parameters,
           CASE WHEN x.indisvalid THEN 'Valid' ELSE 'Invalid' END AS status,
           pg_catalog.pg_stat_get_numscans(i.oid)::text AS scans
    FROM pg_catalog.pg_index x
    JOIN pg_catalog.pg_class i ON i.oid = x.indexrelid
    JOIN pg_catalog.pg_class t ON t.oid = x.indrelid
    JOIN pg_catalog.pg_namespace n ON n.oid = t.relnamespace
    JOIN pg_catalog.pg_am am ON am.oid = i.relam
    WHERE n.nspname NOT IN ('pg_catalog', 'information_schema')
      AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
      AND pg_catalog.has_table_privilege(t.oid, 'SELECT')
      AND EXISTS (
          SELECT 1 FROM members m
          WHERE (m.classid = 'pg_catalog.pg_opclass'::pg_catalog.regclass AND m.objid = ANY(x.indclass::oid[]))
             OR (m.classid = 'pg_catalog.pg_am'::pg_catalog.regclass AND m.objid = am.oid)
      )
    ORDER BY size_bytes DESC, 1, 2 LIMIT 201
)
SELECT 0 AS section, '' AS relation, name, detail, '' AS size, NULL::bigint AS size_bytes,
       '' AS operator_classes, '' AS parameters, '' AS status, '' AS scans FROM counts
UNION ALL SELECT 1, relation, name, detail, '', NULL::bigint, '', '', '', '' FROM columns
UNION ALL SELECT 2, relation, name, detail, pg_catalog.pg_size_pretty(size_bytes), size_bytes,
                 operator_classes, parameters, status, scans FROM indexes
ORDER BY section, size_bytes DESC NULLS LAST, relation, name
        )SQL", 407, {extension});
        ExtensionFootprint output;
        output.counts.columns = {"Object", "Count"};
        output.columns.columns = {"Table", "Column", "Type"};
        output.indexes.columns = {"Table", "Index", "Method", "Size", "Bytes", "Operator classes", "Parameters", "Status", "Scans"};
        for (const auto& row : source.rows) {
            if (row[0] == "0") output.counts.rows.push_back({row[2], row[3]});
            else {
                auto& entries = row[0] == "1" ? output.columns : output.indexes;
                if (entries.rows.size() == 200) entries.truncated = true;
                else if (row[0] == "1") entries.rows.push_back({row[1], row[2], row[3]});
                else entries.rows.emplace_back(row.begin() + 1, row.end());
            }
        }
        return output;
    }

    Result extensionSettings(const std::string& extension) {
        auto prefix = extension;
        if (extension == "vector") {
            prefix = "hnsw";
            // pgvector registers its settings when the library first loads in this backend.
            const auto readableType = query(R"SQL(
                SELECT n.nspname FROM pg_catalog.pg_extension e
                JOIN pg_catalog.pg_namespace n ON n.oid = e.extnamespace
                JOIN pg_catalog.pg_type t ON t.typnamespace = n.oid AND t.typname = 'vector'
                WHERE e.extname = 'vector' AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
                  AND pg_catalog.has_type_privilege(t.oid, 'USAGE')
            )SQL", 1);
            if (!readableType.rows.empty())
                query("SELECT '[0]'::" + sqlQuote(readableType.rows.front().front(), '"') + ".\"vector\" IS NOT NULL", 1);
        }
        if (extension == "pg_cron") prefix = "cron";
        if (extension == "pg_partman") prefix = "pg_partman_bgw";
        return query(R"SQL(
            SELECT name AS "Parameter", setting || CASE WHEN coalesce(unit,'') = '' THEN '' ELSE ' ' || unit END AS "Value",
                   short_desc AS "Description", context AS "Context"
            FROM pg_catalog.pg_settings
            WHERE pg_catalog.split_part(name, '.', 1) = $1
               OR ($2 = 'vector' AND pg_catalog.split_part(name, '.', 1) = 'ivfflat')
            ORDER BY name
        )SQL", 200, {prefix, extension});
    }

    std::vector<ExtensionInfo> extensionInventory() {
        auto data = query(R"sql(
            SELECT coalesce(a.name, e.extname), coalesce(e.extversion, ''),
                   coalesce(a.default_version, ''), coalesce(n.nspname, ''), coalesce(a.comment, ''),
                   coalesce((SELECT pg_catalog.array_to_string(v.requires, ',')
                             FROM pg_catalog.pg_available_extension_versions() v
                             WHERE v.name = a.name AND v.version = a.default_version), '')
            FROM pg_catalog.pg_available_extensions() a
            FULL JOIN pg_catalog.pg_extension e ON e.extname = a.name
            LEFT JOIN pg_catalog.pg_namespace n ON n.oid = e.extnamespace
            ORDER BY 1
        )sql", 2000);
        std::vector<ExtensionInfo> result;
        for (const auto& row : data.rows) {
            ExtensionInfo info{row[0], row[1], row[2], row[3], row[4], {}};
            std::istringstream dependencies(row[5]);
            std::string dependency;
            while (std::getline(dependencies, dependency, ',')) info.requiresExtensions.push_back(dependency);
            result.push_back(std::move(info));
        }
        return result;
    }

    static std::optional<ExtensionPlan> extensionPlan(
        ExtensionAction action, const std::string& name, const std::vector<ExtensionInfo>& inventory) {
        auto target = std::find_if(inventory.begin(), inventory.end(), [&](const auto& entry) { return entry.name == name; });
        if (target == inventory.end()) return {};
        auto identifier = sqlQuote(target->name, '"');
        auto version = sqlQuote(target->available, '\'');
        ExtensionPlan plan{*target, action, {}, {}};
        if (action == ExtensionAction::install) {
            if (!target->installed.empty() || target->available.empty()) return {};
            for (const auto& dependency : target->requiresExtensions) {
                auto item = std::find_if(inventory.begin(), inventory.end(), [&](const auto& entry) {
                    return entry.name == dependency && !entry.installed.empty();
                });
                if (item == inventory.end()) plan.missing.push_back(dependency);
            }
            plan.sql = "CREATE EXTENSION " + identifier + " VERSION " + version + (plan.missing.empty() ? "" : " CASCADE");
        } else if (action == ExtensionAction::update) {
            if (target->installed.empty() || target->available.empty() || target->installed == target->available) return {};
            plan.sql = "ALTER EXTENSION " + identifier + " UPDATE TO " + version;
        } else {
            if (target->installed.empty()) return {};
            plan.sql = "DROP EXTENSION " + identifier + " RESTRICT";
        }
        return plan;
    }

    static void applyExtension(const std::string& uri, const std::string& password, const ExtensionPlan& plan,
                               SQLCancellation* cancellation = nullptr, const std::function<void()>& beforeCommit = {}) {
        if (cancellation) cancellation->checkpoint();
        Database db(uri, password, true, false);
        const auto validateAndApply = [&](Database& db) {
            auto live = extensionPlan(plan.action, plan.target.name, db.extensionInventory());
            if (!live || *live != plan)
                throw std::runtime_error("Extension state changed. Reopen the inventory to review the current version.");
            return db.query(plan.sql);
        };
        if (cancellation) db.cancellableOperation(*cancellation, validateAndApply);
        else validateAndApply(db);
        if (beforeCommit) beforeCommit();
        try {
            db.command("COMMIT");
        } catch (const std::runtime_error&) {
            if (PQstatus(db.connection.get()) != CONNECTION_OK)
                throw std::runtime_error("Commit outcome unknown. Refresh the extension inventory before retrying.");
            throw;
        }
    }

    static void checkExtensionManagement(const std::string& uri) {
        auto plan = [&uri](ExtensionAction action) {
            auto prepared = extensionPlan(action, "hstore", Database(uri).extensionInventory());
            if (!prepared) throw std::runtime_error("Missing hstore fixture plan.");
            return *prepared;
        };
        auto fixtureSQL = [&uri](const std::string& sql) {
            Database db(uri, "", true, false);
            db.command(sql.c_str());
            db.command("COMMIT");
        };
        auto install = plan(ExtensionAction::install);
        applyExtension(uri, "", install);
        try {
            applyExtension(uri, "", install);
            throw std::runtime_error("A stale extension install plan was accepted.");
        } catch (const std::runtime_error& error) {
            if (std::string_view(error.what()).find("Extension state changed") == std::string_view::npos) throw;
        }
        auto removal = plan(ExtensionAction::remove);
        if (removal.target.schema != "public")
            throw std::runtime_error("Extension installation ignored the database's creation schema.");
        fixtureSQL("CREATE TABLE public.dbcowboy_extension_use (value public.hstore)");
        try {
            applyExtension(uri, "", removal);
            throw std::runtime_error("Extension removal unexpectedly dropped dependent objects.");
        } catch (const std::runtime_error& error) {
            if (std::string_view(error.what()).find("cannot drop extension") == std::string_view::npos) throw;
        }
        fixtureSQL("DROP TABLE public.dbcowboy_extension_use");
        applyExtension(uri, "", removal);
        auto older = Database(uri).query(R"sql(
            SELECT pg_catalog.quote_literal(source) FROM pg_catalog.pg_extension_update_paths('hstore')
            JOIN pg_catalog.pg_available_extension_versions() v ON v.name = 'hstore' AND v.version = source
            WHERE target = (SELECT default_version FROM pg_catalog.pg_available_extensions() WHERE name = 'hstore')
              AND path IS NOT NULL AND source <> target
            ORDER BY source DESC LIMIT 1
        )sql");
        if (older.rows.empty()) throw std::runtime_error("The hstore fixture needs a supported upgrade path.");
        fixtureSQL("CREATE EXTENSION hstore VERSION " + older.rows.front().front());
        auto update = plan(ExtensionAction::update);
        applyExtension(uri, "", update);
        auto updated = plan(ExtensionAction::remove);
        if (updated.target.installed != updated.target.available)
            throw std::runtime_error("Extension did not reach the previewed version.");
        applyExtension(uri, "", updated);
    }

    static constexpr auto overview = R"sql(
        SELECT current_database(), pg_size_pretty(pg_database_size(current_database())),
               current_setting('server_version'),
               (SELECT count(*) FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace
                WHERE c.relkind IN ('r', 'p') AND n.nspname <> 'information_schema' AND left(n.nspname, 3) <> 'pg_'
                  AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
                  AND (pg_catalog.has_table_privilege(c.oid, 'SELECT') OR pg_catalog.has_any_column_privilege(c.oid, 'SELECT'))),
               (SELECT count(*) FROM pg_attribute a JOIN pg_type t ON t.oid = a.atttypid
                JOIN pg_class c ON c.oid = a.attrelid JOIN pg_namespace n ON n.oid = c.relnamespace
                JOIN pg_extension e ON e.extnamespace = t.typnamespace AND e.extname = 'vector'
                WHERE t.typname IN ('vector', 'halfvec') AND a.attnum > 0
                  AND NOT a.attisdropped AND c.relkind IN ('r', 'p', 'v', 'm', 'f')
                  AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
                  AND pg_catalog.has_schema_privilege(t.typnamespace, 'USAGE') AND pg_catalog.has_type_privilege(t.oid, 'USAGE')
                  AND pg_catalog.has_column_privilege(c.oid, a.attnum, 'SELECT')),
               (SELECT count(*) FROM pg_extension)
    )sql";

    static constexpr auto largestTables = R"sql(
        SELECT n.nspname AS schema, c.relname AS relation,
               pg_catalog.pg_size_pretty(size.bytes) AS total_size,
               greatest(c.reltuples, 0)::bigint AS estimated_rows
        FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace
        CROSS JOIN LATERAL (SELECT pg_catalog.pg_total_relation_size(c.oid) AS bytes) size
        WHERE c.relkind IN ('r', 'm') AND n.nspname <> 'information_schema'
          AND n.nspname !~ '^pg_' AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
          AND pg_catalog.has_table_privilege(c.oid, 'SELECT')
        ORDER BY size.bytes DESC NULLS LAST, 1, 2 LIMIT 25
    )sql";

    static constexpr auto idleIndexes = R"sql(
        SELECT s.schemaname AS schema, s.relname AS relation, s.indexrelname AS index,
               pg_catalog.pg_size_pretty(size.bytes) AS index_size, stats.stats_reset
        FROM pg_catalog.pg_stat_user_indexes s JOIN pg_catalog.pg_index i ON i.indexrelid = s.indexrelid
        JOIN pg_catalog.pg_stat_database stats ON stats.datname = pg_catalog.current_database()
        CROSS JOIN LATERAL (SELECT pg_catalog.pg_relation_size(s.indexrelid) AS bytes) size
        WHERE s.idx_scan = 0 AND i.indisvalid AND NOT (i.indisunique OR i.indisprimary OR i.indisexclusion)
          AND pg_catalog.has_schema_privilege(s.schemaname, 'USAGE')
          AND pg_catalog.has_table_privilege(s.relid, 'SELECT')
        ORDER BY size.bytes DESC NULLS LAST, 1, 2, 3 LIMIT 25
    )sql";

    static constexpr auto sessions = R"sql(
        SELECT pid, usename AS role, application_name AS application, state,
               wait_event_type, wait_event, query_start, query
        FROM pg_catalog.pg_stat_activity
        WHERE datname = current_database() AND pid <> pg_backend_pid()
        ORDER BY query_start DESC NULLS LAST, pid
    )sql";

    DatabaseHomeSnapshot homeSnapshot() {
        auto section = [&](const char* sql, int limit) -> std::optional<Result> {
            command("SAVEPOINT home_section");
            try {
                auto result = query(sql, limit, {}, true);
                command("RELEASE SAVEPOINT home_section");
                return result;
            } catch (const std::runtime_error&) {
                command("ROLLBACK TO SAVEPOINT home_section");
                command("RELEASE SAVEPOINT home_section");
                return std::nullopt;
            }
        };
        return {section(overview, 1), section(largestTables, 5), section(idleIndexes, 5),
                section("SELECT extname, extversion FROM pg_catalog.pg_extension ORDER BY extname LIMIT 8", 8)};
    }

    static constexpr auto vectorColumns = R"sql(
        SELECT n.nspname AS schema, c.relname AS relation, a.attname AS column_name,
               t.typname AS storage_type, NULLIF(a.atttypmod, -1) AS dimensions,
               indexes.methods AS vector_indexes, tn.nspname AS type_schema, c.relkind::text,
               EXISTS (SELECT 1 FROM pg_catalog.pg_opclass op
                       JOIN pg_catalog.pg_am am ON am.oid = op.opcmethod
                       WHERE am.amname = 'hnsw' AND op.opcintype = t.oid AND op.opcnamespace = tn.oid
                         AND op.opcname = t.typname || '_cosine_ops')::text AS hnsw_available
        FROM pg_catalog.pg_extension e
        JOIN pg_catalog.pg_type t ON t.typnamespace = e.extnamespace
          AND (t.typname IN ('vector','halfvec') OR ($1::boolean AND t.typname = 'sparsevec'))
        JOIN pg_catalog.pg_attribute a ON a.atttypid = t.oid AND a.attnum > 0 AND NOT a.attisdropped
        JOIN pg_catalog.pg_class c ON c.oid = a.attrelid
        JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace
        JOIN pg_catalog.pg_namespace tn ON tn.oid = t.typnamespace
        LEFT JOIN LATERAL (
            SELECT string_agg(DISTINCT am.amname::text, ', ' ORDER BY am.amname::text) AS methods
            FROM pg_catalog.pg_index i
            JOIN pg_catalog.pg_class ix ON ix.oid = i.indexrelid
            JOIN pg_catalog.pg_am am ON am.oid = ix.relam
            WHERE i.indrelid = c.oid AND a.attnum = ANY(i.indkey)
              AND i.indisvalid AND am.amname IN ('hnsw','ivfflat','diskann')
        ) indexes ON true
        WHERE e.extname = 'vector' AND c.relkind IN ('r','p','v','m','f')
          AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
          AND pg_catalog.has_schema_privilege(tn.oid, 'USAGE')
          AND pg_catalog.has_type_privilege(t.oid, 'USAGE')
          AND pg_catalog.has_column_privilege(c.oid, a.attnum, 'SELECT')
        ORDER BY 1, 2, 3
    )sql";

    std::vector<VectorColumnInfo> vectorInventory(bool includeSparse = false) {
        auto result = query(vectorColumns, 2000, {includeSparse ? "true" : "false"});
        std::vector<VectorColumnInfo> columns;
        for (const auto& row : result.rows)
            columns.push_back({row[0], row[1], row[2], row[3], row[4] == "NULL" ? "" : row[4],
                row[5] == "NULL" ? "" : row[5], row[6], row[7], row[8] == "true"});
        return columns;
    }

    VectorColumnHealth vectorHealth(const VectorColumnInfo& column, const std::string& scope) {
        command("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ");
        const auto source = vectorSource(column);
        const auto counts = [](const auto& row, size_t offset = 0) -> VectorColumnHealth::Counts {
            return {std::stoll(row[offset]), std::stoll(row[offset + 1])};
        };
        VectorColumnHealth report;
        const auto from = " FROM " + source.relation + " t";
        const auto totals = query("SELECT count(*), count(" + source.value + ")" + from, 1);
        report.totals = counts(totals.rows.front());
        auto grouped = query("SELECT space::text, pg_catalog.concat_ws(' · ', 'Model ' || (space->>0), "
            "'Revision ' || (space->>1), 'Pipeline ' || (space->>2)), rows, embedded "
            "FROM (SELECT " + source.scope + " AS space, count(*) AS rows, count(" + source.value + ") AS embedded" + from +
            " GROUP BY 1) grouped ORDER BY rows DESC, space LIMIT 100", 100);
        for (auto& row : grouped.rows) report.spaces.push_back({row[0], row[1].empty() ? "Unlabeled space" : row[1], counts(row, 2)});
        const auto filter = "(NULLIF($1, '') IS NULL OR " + source.scope + " = NULLIF($1, '')::jsonb)";
        if (source.linked) {
            const auto& link = *source.linked;
            auto covered = query("SELECT count(*), count(*) FILTER (WHERE EXISTS (SELECT 1" + from + " WHERE " + link.join +
                " AND " + source.value + " IS NOT NULL AND " + filter + ")) FROM " + link.relation + " linked", 1, {scope});
            report.linked = VectorColumnHealth::Linked{link.name, counts(covered.rows.front())};
        }
        auto sample = query("SELECT " + source.value + "::text" + from + " WHERE " + source.value + " IS NOT NULL AND " + filter +
            source.order + " LIMIT 500", 500, {scope});
        for (const auto& row : sample.rows) {
            auto values = VectorLens::components(row.front());
            if (values.empty()) continue;
            const auto norm = std::accumulate(values.begin(), values.end(), 0.0, [](double a, double b) { return std::hypot(a, b); });
            ++report.sampleCount;
            if (norm == 0) ++report.zeroCount;
            ++report.dimensions[values.size()];
            if (!report.norms) report.norms = std::pair(norm, norm);
            else {
                report.norms->first = std::min(report.norms->first, norm);
                report.norms->second = std::max(report.norms->second, norm);
            }
        }
        return report;
    }

    VectorInspection vectorInspect(const VectorColumnInfo& column, std::string space, const std::string& search,
                                   const VectorInvestigation* restore = nullptr, const std::string& labelChoice = {}) {
        command("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ");
        const auto& requestedLabel = restore ? restore->label : labelChoice;
        auto source = vectorSource(column, requestedLabel, true);
        VectorInspection result;
        result.primaryKey = source.primaryKey;
        result.labels = std::move(source.labels);
        result.appliedLabel = source.labelChoice;
        if (!source.unscoped) {
            result.scopes = query("SELECT space::text, pg_catalog.concat_ws(' · ', space->>0, space->>1, space->>2) "
                "FROM (SELECT " + source.scope + " AS space, count(*) AS frequency FROM " + source.relation +
                " t WHERE " + source.value + " IS NOT NULL GROUP BY 1) spaces ORDER BY frequency DESC, space LIMIT 100", 100);
        }
        bool scopeAvailable = true;
        if (!space.empty() && std::none_of(result.scopes.rows.begin(), result.scopes.rows.end(),
            [&](const auto& row) { return row[0] == space; })) {
            auto active = query("SELECT " + source.scope + "::text, pg_catalog.concat_ws(' · ', (" + source.scope +
                ")->>0, (" + source.scope + ")->>1, (" + source.scope + ")->>2) FROM " + source.relation + " t WHERE " +
                source.value + " IS NOT NULL AND " + source.scope + " = $1::jsonb LIMIT 1", 1, {space});
            scopeAvailable = !active.rows.empty();
            if (scopeAvailable) result.scopes.rows.push_back(std::move(active.rows.front()));
            else {
                space.clear();
                result.notice = restore ? "The saved embedding space is unavailable. Showing all spaces." :
                    "The selected embedding space is unavailable. Showing all spaces.";
            }
        }
        result.appliedScope = space;
        auto filter = "(NULLIF($1, '') IS NULL OR " + source.scope + " = NULLIF($1, '')::jsonb)";
        result.coverage = query("SELECT count(*) AS rows, count(" + source.value + ") AS embedded, count(*) - count(" +
            source.value + ") AS missing FROM " + source.relation + " t WHERE " + filter, 1, {space});
        const auto fields = "SELECT " + source.label + " AS label, " + source.value + "::text AS embedding, " +
            source.scope + "::text AS space, (" + source.rowKey + ")::text AS row_key, (" + source.recordKey +
            ")::text AS record_key, " + source.metadata + " AS metadata FROM " + source.from + " WHERE " + source.value + " IS NOT NULL AND " + filter;
        result.rows = query(fields + " AND ($2 = '' OR pg_catalog.strpos(pg_catalog.lower(" + source.label +
            "), pg_catalog.lower($2)) > 0)" + source.order + " LIMIT 501", 500, {space, search}, true);
        const auto appendNotice = [&](std::string message) {
            if (!result.notice.empty()) result.notice += " ";
            result.notice += message;
        };
        const auto findBookmark = [&](const std::optional<VectorBookmark>& selected, const char* description) -> std::string {
            if (!selected) return {};
            if (!source.primaryKey.empty() && selected->columns == source.primaryKey) {
                std::unique_ptr<JsonParser, decltype(&g_object_unref)> json(json_parser_new(), g_object_unref);
                if (json_parser_load_from_data(json.get(), selected->key.c_str(), selected->key.size(), nullptr)) {
                    auto root = json_parser_get_root(json.get());
                    if (root && JSON_NODE_HOLDS_ARRAY(root) && json_array_get_length(json_node_get_array(root)) == source.primaryKey.size()) {
                        auto row = std::find_if(result.rows.rows.begin(), result.rows.rows.end(), [&](const auto& item) { return item[3] == selected->key; });
                        if (row != result.rows.rows.end()) return row->at(3);
                        if (result.ranked) {
                            appendNotice(std::string("The saved ") + description + " is outside the current ranked results.");
                            return {};
                        }
                        auto live = query(fields + " AND (" + source.rowKey + ") = $2::jsonb LIMIT 1", 1, {space, selected->key});
                        if (!live.rows.empty()) {
                            const auto key = live.rows.front()[3];
                            if (std::none_of(result.rows.rows.begin(), result.rows.rows.end(), [&](const auto& item) { return item[3] == key; }))
                                result.rows.rows.push_back(std::move(live.rows.front()));
                            return key;
                        }
                    }
                }
            }
            appendNotice(std::string("The saved ") + description + " is unavailable or its primary key changed.");
            return {};
        };
        if (restore && scopeAvailable) {
            if (const auto& search = restore->rankedSearch) {
                const auto key = findBookmark(search->seed, "search seed");
                const auto seed = std::ranges::find_if(result.rows.rows, [&](const auto& row) { return row[3] == key; });
                if (!key.empty() && seed != result.rows.rows.end()) {
                    const auto metric = static_cast<VectorMetric>(search->metric);
                    bool valid = search->metric >= 0 && search->metric <= 2;
                    try { if (valid) validateVector((*seed)[1], metric, column.dimensions); }
                    catch (const std::runtime_error&) { valid = false; }
                    if ((*seed)[2] != search->scope) {
                        appendNotice("The saved search seed changed embedding spaces. Showing the regular sample.");
                    } else if (!valid) {
                        appendNotice("The saved search seed is invalid for this distance metric. Showing the regular sample.");
                    } else {
                        disableVectorIndexes();
                        auto ranked = query(vectorSearchSQL(column, source, metric, true, true), 25,
                            {search->scope, (*seed)[1], search->filter});
                        result.rows = vectorNeighborSample(ranked);
                        result.ranked = true;
                    }
                }
            }
            result.restoredFocus = findBookmark(restore->focus, "focus");
            result.restoredPin = findBookmark(restore->pin, "reference");
        }
        if (!requestedLabel.empty() && result.appliedLabel.empty()) {
            if (!result.notice.empty()) result.notice += " ";
            result.notice += "The selected label is unavailable. Using automatic labels.";
        }
        return result;
    }

private:
    static void validateVector(const std::string& seed, VectorMetric metric, const std::string& dimensions = {}) {
        if (seed.size() > 512 * 1024)
            throw std::runtime_error("Use a numeric array with 1–16,000 finite vector components.");
        auto values = VectorLens::components(seed);
        if (values.empty() || values.size() > 16000)
            throw std::runtime_error("Use a numeric array with 1–16,000 finite vector components.");
        if (!dimensions.empty() && dimensions != std::to_string(values.size()))
            throw std::runtime_error("This column requires " + dimensions + " vector components. The input has " +
                std::to_string(values.size()) + ".");
        if (metric == VectorMetric::cosine && std::none_of(values.begin(), values.end(), [](double value) { return value != 0; }))
            throw std::runtime_error("Cosine distance requires a nonzero vector.");
    }

    void disableVectorIndexes() {
        command("SET LOCAL enable_indexscan = off");
        command("SET LOCAL enable_indexonlyscan = off");
        command("SET LOCAL enable_bitmapscan = off");
        command("SET LOCAL enable_seqscan = on");
    }

    void verifyVectorAnchor(const VectorSource& source, const std::vector<std::string>& anchor) {
        const auto key = anchor.at(3) == "NULL" ? source.recordKey : source.rowKey;
        const auto& identity = anchor.at(3) == "NULL" ? anchor.at(4) : anchor.at(3);
        auto live = query("SELECT 1 FROM " + source.relation + " t WHERE (" + key + ") = $1::jsonb AND " +
            source.scope + " = $2::jsonb AND " + source.value + "::text = $3 LIMIT 1", 1, {identity, anchor.at(2), anchor.at(1)});
        if (live.rows.empty()) throw std::runtime_error("An anchor changed or was removed. Load a fresh sample and select it again.");
    }

    std::string vectorSearchSQL(const VectorColumnInfo& column, const VectorSource& source, VectorMetric metric,
                                bool stableTies, bool includeEmbeddings = false) {
        auto op = metric == VectorMetric::l2 ? "<->" : metric == VectorMetric::innerProduct ? "<#>" : "<=>";
        auto typeSchema = identifier(column.typeSchema);
        auto type = typeSchema + "." + identifier(column.storage);
        auto anchor = "CAST($2 AS " + type + ")";
        auto distance = source.value + " OPERATOR(" + typeSchema + "." + op + ") " + anchor;
        if (column.dimensions.empty()) distance = "CASE WHEN " + typeSchema + ".vector_dims(" + source.value + ") = " + typeSchema +
            ".vector_dims(" + anchor + ") THEN " + distance + " END";
        const auto preview = includeEmbeddings ? ", " + source.value + "::text AS embedding, " + source.metadata + " AS metadata" : "";
        return "SELECT " + source.label + " AS label, " + distance + " AS distance, " + source.scope + "::text AS space, (" +
            source.rowKey + ")::text AS row_key, (" + source.recordKey + ")::text AS record_key" + preview + " FROM " + source.from + " WHERE " +
            source.value + " IS NOT NULL AND (NULLIF($1, '') IS NULL OR " + source.scope +
            " = NULLIF($1, '')::jsonb) AND ($3 = '' OR pg_catalog.strpos(pg_catalog.lower(" + source.label +
            "), pg_catalog.lower($3)) > 0) AND (" + distance + ") < 'Infinity'::double precision ORDER BY distance" +
            (stableTies ? ", label, row_key" : "") + " LIMIT 25";
    }

public:
    Result vectorNeighbors(const VectorColumnInfo& column, const std::string& space, const std::string& search,
                           const std::string& seed, VectorMetric metric, const std::string& labelChoice = {}) {
        validateVector(seed, metric, column.dimensions);
        auto source = vectorSource(column, labelChoice, true);
        disableVectorIndexes();
        return query(vectorSearchSQL(column, source, metric, true, true), 25, {space, seed, search});
    }

    static Result vectorNeighborSample(const Result& ranked) {
        constexpr std::array<size_t, 7> order{0, 5, 2, 3, 4, 6, 1};
        Result result;
        for (const auto index : order) result.columns.push_back(ranked.columns.at(index));
        for (const auto& source : ranked.rows) {
            auto& row = result.rows.emplace_back();
            for (const auto index : order) row.push_back(source.at(index));
        }
        return result;
    }

    VectorSearchQuality vectorSearchQuality(const VectorColumnInfo& column, const std::vector<std::string>& anchor,
                                            const std::string& filter, VectorMetric metric, const std::string& labelChoice = {}) {
        validateVector(anchor.at(1), metric);
        command("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ");
        auto source = vectorSource(column, labelChoice);
        if (source.rowKey == "NULL::jsonb") throw std::runtime_error("Search quality requires a readable primary key.");
        verifyVectorAnchor(source, anchor);
        auto indexes = query(R"sql(
            WITH RECURSIVE tables(oid) AS (
                SELECT $1::pg_catalog.regclass::oid
                UNION SELECT i.inhrelid FROM tables t JOIN pg_catalog.pg_inherits i ON i.inhparent = t.oid
            )
            SELECT ns.nspname, ix.relname FROM tables t JOIN pg_catalog.pg_index i ON i.indrelid = t.oid
            JOIN pg_catalog.pg_class ix ON ix.oid = i.indexrelid
            JOIN pg_catalog.pg_namespace ns ON ns.oid = ix.relnamespace
            JOIN pg_catalog.pg_am a ON a.oid = ix.relam
            WHERE i.indisvalid AND a.amname IN ('hnsw', 'ivfflat')
        )sql", 10000, {source.relation});
        auto sql = vectorSearchSQL(column, source, metric, false);
        std::vector<std::string> parameters{anchor.at(2), anchor.at(1), filter};
        auto run = [&] {
            VectorSearchRun result;
            result.plan = query("EXPLAIN (ANALYZE, VERBOSE, FORMAT JSON, TIMING OFF) " + sql, 1, parameters).rows.at(0).at(0);
            result.parsePlan();
            result.approximate = std::any_of(indexes.rows.begin(), indexes.rows.end(), [&](const auto& index) {
                return result.indexes.contains({index[0], index[1]});
            });
            result.rows = query(sql, 25, parameters).rows;
            return result;
        };
        auto planned = run();
        disableVectorIndexes();
        auto exact = run();
        if (exact.approximate) throw std::runtime_error("PostgreSQL still used an approximate index for the baseline.");
        std::set<std::string> keys;
        for (const auto& row : exact.rows) keys.insert(row[3]);
        const auto shared = static_cast<size_t>(std::count_if(planned.rows.begin(), planned.rows.end(),
            [&](const auto& row) { return keys.contains(row[3]); }));
        return {std::move(planned), std::move(exact), shared};
    }

    Result vectorCounterparts(const VectorColumnInfo& column, const std::string& recordKey, const std::string& space,
                              const std::string& labelChoice = {}) {
        auto source = vectorSource(column, labelChoice);
        if (recordKey == "NULL" || source.recordKey == "NULL::jsonb")
            throw std::runtime_error("Pipeline comparison requires a readable record key or foreign key.");
        return query("SELECT " + source.label + " AS label, " + source.value + "::text AS embedding, " + source.scope +
            "::text AS space, (" + source.rowKey + ")::text AS row_key, (" + source.recordKey + ")::text AS record_key FROM " + source.from +
            " WHERE " + source.value + " IS NOT NULL AND " + source.scope + " = $1::jsonb AND (" + source.recordKey +
            ") = $2::jsonb" + source.order + " LIMIT 501", 500, {space, recordKey});
    }

    std::vector<VectorRankChange> vectorComparePipelines(const VectorColumnInfo& column, const std::vector<std::string>& left,
                                                        const std::vector<std::string>& right, VectorMetric metric,
                                                        const std::string& labelChoice = {}) {
        if (left.at(2) == right.at(2) || left.at(4) == "NULL" || left.at(4) != right.at(4))
            throw std::runtime_error("Choose embeddings for the same record in different spaces.");
        validateVector(left.at(1), metric);
        validateVector(right.at(1), metric);
        command("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ");
        auto source = vectorSource(column, labelChoice);
        if (source.recordKey == "NULL::jsonb") throw std::runtime_error("The underlying record key is unavailable.");
        verifyVectorAnchor(source, left);
        verifyVectorAnchor(source, right);
        disableVectorIndexes();
        auto sql = vectorSearchSQL(column, source, metric, true);
        auto a = query(sql, 25, {left[2], left[1], ""});
        auto b = query(sql, 25, {right[2], right[1], ""});
        return compareVectorRanks(a.rows, b.rows, left[4]);
    }

    static constexpr int browsePageSize = 250;

    std::optional<std::vector<std::string>> readableProjection(const Relation& relation) {
        const auto table = identifier(relation.schema) + "." + identifier(relation.name);
        const auto grants = query(R"sql(
            SELECT pg_catalog.has_table_privilege(c.oid, 'SELECT')::text, a.attname
            FROM pg_catalog.pg_class c
            LEFT JOIN pg_catalog.pg_attribute a ON a.attrelid = c.oid AND a.attnum > 0 AND NOT a.attisdropped
                AND pg_catalog.has_column_privilege(c.oid, a.attnum, 'SELECT')
            WHERE c.oid = $1::pg_catalog.regclass
            ORDER BY a.attnum
        )sql", 1600, {table}, true);
        if (!grants.rows.empty() && grants.rows.front()[0] == "true") return std::nullopt;
        std::vector<std::string> columns;
        for (const auto& row : grants.rows) if (!row[1].empty()) columns.push_back(row[1]);
        if (columns.empty()) throw std::runtime_error("The current role cannot read any columns in this relation.");
        return columns;
    }

    Result browse(const Relation& relation, size_t page = 0) {
        command("SET LOCAL search_path = pg_catalog");
        const auto table = identifier(relation.schema) + "." + identifier(relation.name);
        const auto readable = readableProjection(relation);
        std::string order;
        std::vector<std::string> primaryKey;
        if (relation.keyed && relation.editable()) {
            auto key = query(R"sql(
                SELECT a.attname
                FROM pg_catalog.pg_index i
                CROSS JOIN LATERAL pg_catalog.unnest(i.indkey) WITH ORDINALITY AS part(number, position)
                JOIN pg_catalog.pg_attribute a ON a.attrelid = i.indrelid AND a.attnum = part.number
                WHERE i.indrelid = pg_catalog.to_regclass($1) AND i.indisprimary
                  AND part.position <= i.indnkeyatts ORDER BY part.position
            )sql", 32, {table});
            const bool keyReadable = !readable || std::ranges::all_of(key.rows, [&](const auto& column) {
                return std::ranges::find(*readable, column.front()) != readable->end();
            });
            if (keyReadable) for (const auto& column : key.rows) {
                primaryKey.push_back(column.front());
                order += order.empty() ? " ORDER BY " : ", ";
                order += "t." + identifier(column.front());
            }
        }
        // A truncated row preview leaves the connection busy, so read grants first.
        std::optional<RowEditAccess> editAccess;
        if (relation.editable() && !readable) {
            const auto grants = query(rowEditAccessSQL, 1, {table}).rows.front();
            editAccess = RowEditAccess{grants[0] == "true", grants[1] == "true", grants[2] == "true"};
        }
        std::string projection;
        if (readable) for (const auto& column : *readable) {
            if (!projection.empty()) projection += ", ";
            projection += "t." + identifier(column);
        }
        else projection = editAccess ? "t.*, pg_catalog.to_jsonb(t)::text" : "t.*";
        auto result = query("SELECT " + projection + " FROM " + table + " AS t" + order + " LIMIT $1 OFFSET $2", browsePageSize,
                            {std::to_string(browsePageSize + 1), std::to_string(page * browsePageSize)});
        result.primaryKey = std::move(primaryKey);
        result.rowEditAccess = readable ? std::optional{RowEditAccess{false, false, false}} : editAccess;
        result.partialProjection = readable.has_value();
        if (editAccess) {
            result.columns.pop_back();
            for (size_t index = 0; index < result.rows.size(); ++index) {
                auto& row = result.rows[index];
                result.snapshots.push_back(std::move(row.back()));
                row.pop_back();
                result.nullColumns[index].pop_back();
            }
        }
        return result;
    }

    static std::string tableDraft(const Relation& relation, const std::optional<std::vector<std::string>>& columns = std::nullopt) {
        std::string projection = columns ? "" : "*";
        if (columns) for (const auto& column : *columns) {
            if (!projection.empty()) projection += ", ";
            projection += sqlQuote(column, '"');
        }
        return "SELECT " + projection + " FROM " + sqlQuote(relation.schema, '"') + "." + sqlQuote(relation.name, '"') + " LIMIT 100;";
    }

    static std::string vectorTableDraft(const std::string& extensionSchema) {
        return "-- Match the dimension to the embeddings you will store.\n"
            "CREATE TABLE documents (\n"
            "    id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,\n"
            "    content text NOT NULL,\n"
            "    embedding " + sqlQuote(extensionSchema, '"') + ".\"vector\"(384)\n);";
    }

    static std::string vectorIndexDraft(const VectorColumnInfo& column, VectorMetric metric) {
        constexpr auto expressionGuide =
            "-- Use a fixed-dimension expression and a predicate for that embedding space.\n"
            "-- Choose an operator class that matches the distance used by your query.\n"
            "-- CREATE INDEX ON schema_name.table_name USING hnsw\n"
            "--     ((embedding::extension_schema.vector(dimensions)) extension_schema.vector_cosine_ops)\n"
            "--     WHERE embedding_space = 'replace_me';";
        const int limit = column.storage == "halfvec" ? 4000 : 2000;
        const auto dimensions = std::atoi(column.dimensions.c_str());
        if (dimensions <= 0)
            return std::string("-- The column does not declare a fixed dimension.\n") + expressionGuide;
        if (column.canExplore() && dimensions > limit)
            return "-- " + std::to_string(dimensions) + " dimensions exceed this HNSW type's limit of " +
                std::to_string(limit) + ". Choose an indexable cast or reduced-dimension expression.\n" + expressionGuide;
        const auto quote = [](const std::string& name) { return sqlQuote(name, '"'); };
        const auto distance = metric == VectorMetric::l2 ? "_l2_ops" :
            metric == VectorMetric::innerProduct ? "_ip_ops" : "_cosine_ops";
        const auto sparseNote = column.canExplore() ? "" : "-- HNSW supports up to 1,000 nonzero elements per sparse vector.\n";
        return std::string("-- HNSW index draft. Building this index can block writes until the transaction ends.\n"
            "-- Use an external session for CREATE INDEX CONCURRENTLY.\n") + sparseNote +
            "CREATE INDEX ON " + quote(column.schema) + "." + quote(column.table) + " USING hnsw\n"
            "    (" + quote(column.column) + " " + quote(column.typeSchema) + "." + quote(column.storage + distance) + ")\n"
            "    WITH (m = 16, ef_construction = 64);";
    }

    static void checkVectorDrafts(const std::string& uri, VectorColumnInfo column, const VectorColumnInfo& sparse) {
        const auto index = vectorIndexDraft(column, VectorMetric::l2);
        if (SQLLanguage::statements(index).size() != 1)
            throw std::runtime_error("The fixed-dimension vector index draft is not a single statement.");
        Database db(uri, "", true);
        db.command(index.c_str());
        const auto sparseIndex = vectorIndexDraft(sparse, VectorMetric::l2);
        if (SQLLanguage::statements(sparseIndex).size() != 1)
            throw std::runtime_error("The fixed-dimension sparse vector draft is not a single statement.");
        db.command(sparseIndex.c_str());
        const auto indexes = db.query(R"SQL(
            SELECT opc.opcname, n.nspname FROM pg_catalog.pg_index x
            JOIN pg_catalog.pg_opclass opc ON opc.oid = ANY(x.indclass::oid[])
            JOIN pg_catalog.pg_namespace n ON n.oid = opc.opcnamespace
            WHERE (x.indrelid = 'public.dbcowboy_vector_lab'::pg_catalog.regclass AND opc.opcname = 'halfvec_l2_ops')
               OR (x.indrelid = 'public.dbcowboy_sparse_vector_draft'::pg_catalog.regclass AND opc.opcname = 'sparsevec_l2_ops')
            ORDER BY 1
        )SQL");
        if (indexes.rows != std::vector<std::vector<std::string>>{
            {"halfvec_l2_ops", column.typeSchema}, {"sparsevec_l2_ops", sparse.typeSchema}})
            throw std::runtime_error("The draft did not build the selected HNSW operator class.");
        db.command("SET LOCAL search_path TO public");
        const auto table = vectorTableDraft(column.typeSchema);
        db.command(table.c_str());
        db.command("ROLLBACK");
        column.dimensions.clear();
        if (!SQLLanguage::statements(vectorIndexDraft(column, VectorMetric::l2)).empty())
            throw std::runtime_error("The mixed-dimension vector draft contained executable SQL.");
        column.dimensions = "4096";
        if (!SQLLanguage::statements(vectorIndexDraft(column, VectorMetric::cosine)).empty())
            throw std::runtime_error("The oversized vector draft contained executable SQL.");
    }

    Result referenceDrafts(const Relation& relation, const std::string& rowValues,
                           std::optional<std::string> column = {}) {
        return query(R"sql(
            SELECT f.conname::text, tn.nspname::text || '.' || dst.relname::text,
                   CASE WHEN pg_catalog.bool_or(($3::jsonb ->> a.attname) IS NULL) THEN NULL
                        ELSE pg_catalog.format('SELECT * FROM %I.%I WHERE %s LIMIT 100;',
                             tn.nspname, dst.relname,
                             pg_catalog.string_agg(
                                 pg_catalog.format('%I = %L', b.attname, $3::jsonb ->> a.attname), ' AND ' ORDER BY part.position))
                   END AS draft_sql
            FROM pg_catalog.pg_constraint f
            JOIN pg_catalog.pg_class src ON src.oid = f.conrelid
            JOIN pg_catalog.pg_namespace sn ON sn.oid = src.relnamespace
            JOIN pg_catalog.pg_class dst ON dst.oid = f.confrelid
            JOIN pg_catalog.pg_namespace tn ON tn.oid = dst.relnamespace
            CROSS JOIN LATERAL ROWS FROM (pg_catalog.unnest(f.conkey), pg_catalog.unnest(f.confkey))
                WITH ORDINALITY AS part(source_number, target_number, position)
            JOIN pg_catalog.pg_attribute a ON a.attrelid = src.oid AND a.attnum = part.source_number
            JOIN pg_catalog.pg_attribute b ON b.attrelid = dst.oid AND b.attnum = part.target_number
            WHERE f.contype = 'f' AND sn.nspname = $1 AND src.relname = $2
              AND ($6 = '' OR src.oid::text = $6)
              AND pg_catalog.has_schema_privilege(sn.oid, 'USAGE')
              AND pg_catalog.has_table_privilege(src.oid, 'SELECT')
              AND pg_catalog.has_schema_privilege(tn.oid, 'USAGE')
              AND pg_catalog.has_table_privilege(dst.oid, 'SELECT')
            GROUP BY f.oid, f.conname, tn.nspname, dst.relname
            HAVING NOT $4::boolean OR pg_catalog.bool_or(a.attname::text = $5)
            ORDER BY f.conname, f.oid
            LIMIT 101
        )sql", 100, {relation.schema, relation.name, rowValues, column ? "true" : "false", column.value_or(""), relation.objectId});
    }

    Result relationshipGraph(const Relation& focus, bool wholeSchema) {
        return query(R"sql(
            SELECT f.conname::text,
                   sn.nspname::text, src.relname::text, src.relkind::text,
                   EXISTS (SELECT FROM pg_catalog.pg_index i WHERE i.indrelid = src.oid AND i.indisprimary),
                   tn.nspname::text, dst.relname::text, dst.relkind::text,
                   EXISTS (SELECT FROM pg_catalog.pg_index i WHERE i.indrelid = dst.oid AND i.indisprimary),
                   cols.source_columns, cols.target_columns, src.oid::text, dst.oid::text
            FROM pg_catalog.pg_constraint f
            JOIN pg_catalog.pg_class src ON src.oid = f.conrelid
            JOIN pg_catalog.pg_namespace sn ON sn.oid = src.relnamespace
            JOIN pg_catalog.pg_class dst ON dst.oid = f.confrelid
            JOIN pg_catalog.pg_namespace tn ON tn.oid = dst.relnamespace
            CROSS JOIN LATERAL (
                SELECT pg_catalog.string_agg(pg_catalog.quote_ident(a.attname::text), ', ' ORDER BY part.position) AS source_columns,
                       pg_catalog.string_agg(pg_catalog.quote_ident(b.attname::text), ', ' ORDER BY part.position) AS target_columns
                FROM ROWS FROM (pg_catalog.unnest(f.conkey), pg_catalog.unnest(f.confkey))
                     WITH ORDINALITY AS part(source_number, target_number, position)
                JOIN pg_catalog.pg_attribute a ON a.attrelid = src.oid AND a.attnum = part.source_number
                JOIN pg_catalog.pg_attribute b ON b.attrelid = dst.oid AND b.attnum = part.target_number
            ) cols
            WHERE f.contype = 'f' AND (NOT $3::boolean OR f.conparentid = 0)
              AND ((sn.nspname = $1 AND ($3::boolean OR src.relname = $2))
                OR (tn.nspname = $1 AND ($3::boolean OR dst.relname = $2)))
              AND pg_catalog.has_schema_privilege(sn.oid, 'USAGE')
              AND pg_catalog.has_schema_privilege(tn.oid, 'USAGE')
              AND pg_catalog.has_table_privilege(src.oid, 'SELECT')
              AND pg_catalog.has_table_privilege(dst.oid, 'SELECT')
            ORDER BY sn.nspname, src.relname, tn.nspname, dst.relname, f.conname, f.oid
            LIMIT 41
        )sql", 40, {focus.schema, focus.name, wholeSchema ? "true" : "false"});
    }

    static RelationshipGraph decodeRelationshipGraph(const Result& result) {
        RelationshipGraph graph{{}, result.truncated};
        for (const auto& row : result.rows)
            graph.links.push_back({row[0], {row[1], row[2], row[3], row[4] == "t", row[11]},
                                   {row[5], row[6], row[7], row[8] == "t", row[12]}, row[9], row[10]});
        return graph;
    }

    Result inspect(const Relation& relation, RelationSection section) {
        if (section == RelationSection::rows) return browse(relation);
        auto table = identifier(relation.schema) + "." + identifier(relation.name);
        std::unique_ptr<char, decltype(&PQfreemem)> literal(
            PQescapeLiteral(connection.get(), table.data(), table.size()), PQfreemem);
        if (!literal) throw std::runtime_error(PQerrorMessage(connection.get()));
        std::string oid = std::string(literal.get()) + "::pg_catalog.regclass";
        if (section == RelationSection::indexes)
            return query("SELECT i.indexrelid::pg_catalog.regclass AS name, i.indisunique AS is_unique, "
                         "i.indisprimary AS primary_key, s.idx_scan AS scans, "
                         "pg_catalog.pg_get_indexdef(i.indexrelid) AS definition, am.amname AS method, "
                         "pg_catalog.pg_size_pretty(pg_catalog.pg_relation_size(i.indexrelid)) AS size, "
                         "s.idx_tup_read AS entries_read, i.indisvalid AS valid FROM pg_catalog.pg_index i "
                         "JOIN pg_catalog.pg_class ix ON ix.oid = i.indexrelid JOIN pg_catalog.pg_am am ON am.oid = ix.relam "
                         "LEFT JOIN pg_catalog.pg_stat_all_indexes s ON s.indexrelid = i.indexrelid "
                         "WHERE i.indrelid = " + oid + " AND pg_catalog.has_table_privilege(i.indrelid, 'SELECT') ORDER BY 1");
        if (section == RelationSection::columns)
            return query("SELECT a.attname AS name, pg_catalog.format_type(a.atttypid, a.atttypmod) AS type, "
                         "a.attnotnull AS required, pg_catalog.pg_get_expr(d.adbin,d.adrelid) AS default_value, "
                         "pg_catalog.col_description(a.attrelid,a.attnum) AS description FROM pg_catalog.pg_attribute a "
                         "LEFT JOIN pg_catalog.pg_attrdef d ON (d.adrelid,d.adnum) = (a.attrelid,a.attnum) "
                         "WHERE a.attrelid = " + oid + " AND a.attnum > 0 AND NOT a.attisdropped "
                         "AND pg_catalog.has_column_privilege(a.attrelid, a.attnum, 'SELECT') ORDER BY a.attnum");
        if (section == RelationSection::overview)
            return query(R"sql(
                WITH RECURSIVE tree AS (
                    SELECT oid, relkind FROM pg_catalog.pg_class WHERE oid = $1::pg_catalog.regclass
                    UNION ALL
                    SELECT child.oid, child.relkind FROM tree
                    JOIN pg_catalog.pg_inherits i ON i.inhparent = tree.oid
                    JOIN pg_catalog.pg_class child ON child.oid = i.inhrelid WHERE tree.relkind = 'p'
                ), storage AS (
                    SELECT oid, relkind FROM tree WHERE relkind <> 'p'
                )
                SELECT pg_catalog.pg_size_pretty(coalesce(sum(pg_catalog.pg_total_relation_size(storage.oid)), 0)) AS total_size,
                       pg_catalog.pg_size_pretty(coalesce(sum(pg_catalog.pg_table_size(storage.oid)), 0)) AS table_size,
                       pg_catalog.pg_size_pretty(coalesce(sum(pg_catalog.pg_indexes_size(storage.oid)), 0)) AS index_size,
                       (SELECT count(*) FROM pg_catalog.pg_index i JOIN storage s ON s.oid = i.indrelid) AS indexes,
                       count(*) FILTER (WHERE storage.relkind IN ('r', 'm', 'f')) AS storage_relations,
                       sum(s.n_live_tup) AS estimated_live_rows, sum(s.n_dead_tup) AS estimated_dead_rows,
                       max(greatest(s.last_analyze, s.last_autoanalyze)) AS last_analyzed,
                       max(greatest(s.last_vacuum, s.last_autovacuum)) AS last_vacuumed
                FROM storage LEFT JOIN pg_catalog.pg_stat_all_tables s ON s.relid = storage.oid
            )sql", 1, {table});
        std::string related = section == RelationSection::relationships ? " OR f.confrelid = " + oid : "";
        return query("SELECT f.conname AS constraint_name, f.conrelid::pg_catalog.regclass AS source, "
                     "f.confrelid::pg_catalog.regclass AS target, pg_catalog.pg_get_constraintdef(f.oid) AS definition "
                     "FROM pg_catalog.pg_constraint f JOIN pg_catalog.pg_class src ON src.oid = f.conrelid "
                     "JOIN pg_catalog.pg_class dst ON dst.oid = f.confrelid "
                     "WHERE f.contype = 'f' AND (f.conrelid = " + oid + related + ") "
                     "AND pg_catalog.has_schema_privilege(src.relnamespace, 'USAGE') "
                     "AND pg_catalog.has_schema_privilege(dst.relnamespace, 'USAGE') "
                     "AND pg_catalog.has_table_privilege(src.oid, 'SELECT') "
                     "AND pg_catalog.has_table_privilege(dst.oid, 'SELECT') "
                     "ORDER BY source, target, constraint_name");
    }
};

